/*
 * HttpArena engine entry: proxygen (classic HTTPServer + HQServer for H3).
 *
 * Serves the baseline endpoints over:
 *   - HTTP/1.1 on :8080          (profiles baseline, pipelined, limited-conn)
 *   - HTTP/2 + TLS on :8443/tcp  (profile baseline-h2)
 *   - HTTP/3 (QUIC) on :8443/udp (profile baseline-h3)
 *
 * The H1/H2 path uses proxygen::HTTPServer; the H3 path uses the HQServer sample
 * (proxygen::proxygenhqserver). Both reuse the same RequestHandler
 * (BaselineHandler) -- for H3 it is wrapped in RequestHandlerAdaptor, which
 * exposes a RequestHandler as an HTTPTransactionHandler.
 *
 * Endpoints:
 *   GET|POST /baseline11, /baseline2  -> text/plain sum (see baseline_logic.h)
 *   GET|POST /pipeline                -> text/plain "ok"
 *   anything else / other methods     -> 405
 */
#include "baseline_logic.h"

#include <folly/init/Init.h>
#include <folly/io/IOBufQueue.h>
#include <folly/portability/Unistd.h>
#include <proxygen/httpserver/HTTPServer.h>
#include <proxygen/httpserver/RequestHandler.h>
#include <proxygen/httpserver/RequestHandlerAdaptor.h>
#include <proxygen/httpserver/RequestHandlerFactory.h>
#include <proxygen/httpserver/ResponseBuilder.h>
#include <proxygen/httpserver/samples/hq/HQServer.h>
#include <quic/QuicConstants.h>
#include <quic/state/TransportSettings.h>

using namespace proxygen;
using folly::SocketAddress;
using Protocol = HTTPServer::Protocol;

namespace {

class BaselineHandler : public RequestHandler {
 public:
  void onRequest(std::unique_ptr<HTTPMessage> headers) noexcept override {
    headers_ = std::move(headers);
  }

  void onBody(std::unique_ptr<folly::IOBuf> body) noexcept override {
    if (body) {
      body_.append(std::move(body));
    }
  }

  void onEOM() noexcept override {
    auto method = headers_->getMethod();
    if (method != HTTPMethod::GET && method != HTTPMethod::HEAD &&
        method != HTTPMethod::POST) {
      ResponseBuilder(downstream_)
          .status(405, "Method Not Allowed")
          .header(HTTP_HEADER_CONTENT_TYPE, "text/plain")
          .body("Method Not Allowed")
          .sendWithEOM();
      return;
    }

    auto path = headers_->getPathAsStringPiece();
    std::string out;
    if (path == "/pipeline") {
      out = "ok";
    } else {
      long long sum = httparena::sumQueryParams(*headers_);
      if (!body_.empty()) {
        auto buf = body_.move();
        buf->coalesce();
        sum += httparena::parseBody(folly::StringPiece{
            reinterpret_cast<const char*>(buf->data()), buf->length()});
      }
      out = folly::to<std::string>(sum);
    }

    ResponseBuilder(downstream_)
        .status(200, "OK")
        .header(HTTP_HEADER_CONTENT_TYPE, "text/plain")
        .body(std::move(out))
        .sendWithEOM();
  }

  void onUpgrade(UpgradeProtocol) noexcept override {
  }
  void onError(ProxygenError) noexcept override {
    delete this;
  }
  void requestComplete() noexcept override {
    delete this;
  }

 private:
  std::unique_ptr<HTTPMessage> headers_;
  folly::IOBufQueue body_{folly::IOBufQueue::cacheChainLength()};
};

class BaselineHandlerFactory : public RequestHandlerFactory {
 public:
  void onServerStart(folly::EventBase*) noexcept override {
  }
  void onServerStop() noexcept override {
  }
  RequestHandler* onRequest(RequestHandler*, HTTPMessage*) noexcept override {
    return new BaselineHandler();
  }
};

} // namespace

DEFINE_int32(http_port, 8080, "HTTP/1.1 port");
DEFINE_int32(h2_port, 8443, "HTTP/2 (TLS) TCP port");
DEFINE_int32(h3_port, 8443, "HTTP/3 (QUIC) UDP port");
DEFINE_string(cert, "/certs/server.crt", "TLS certificate file");
DEFINE_string(key, "/certs/server.key", "TLS private key file");
DEFINE_int32(threads, 0, "IO threads (<=0 => number of cores)");

int main(int argc, char* argv[]) {
  folly::Init init(&argc, &argv);

  size_t threads = FLAGS_threads > 0
                       ? static_cast<size_t>(FLAGS_threads)
                       : static_cast<size_t>(sysconf(_SC_NPROCESSORS_ONLN));

  // --- HTTP/3 (QUIC) via HQServer, started in its own background threads. ---
  // Reuse BaselineHandler through RequestHandlerAdaptor (RequestHandler ->
  // HTTPTransactionHandler).
  quic::samples::HTTPTransactionHandlerProvider hqProvider =
      [](proxygen::HTTPMessage*) -> proxygen::HTTPTransactionHandler* {
    return new proxygen::RequestHandlerAdaptor(new BaselineHandler());
  };
  quic::samples::HQServerParams hqParams;
  hqParams.serverThreads = threads;
  // QUIC transport tuning, mirroring proxygen/lib/http/coro/benchmark.
  hqParams.transportSettings.maxNumPTOs = 1000;
  hqParams.transportSettings.maxCwndInMss = quic::kLargeMaxCwndInMss;
  hqParams.transportSettings.batchingMode =
      quic::QuicBatchingMode::BATCHING_MODE_GSO;
  hqParams.transportSettings.maxBatchSize = 48;
  hqParams.transportSettings.dataPathType =
      quic::DataPathType::ContinuousMemory;
  hqParams.transportSettings.writeConnectionDataPacketsLimit = 48;
  std::unique_ptr<quic::samples::ScopedHQServer> h3Server;
  try {
    h3Server = quic::samples::ScopedHQServer::start(
        hqParams,
        SocketAddress("0.0.0.0", FLAGS_h3_port, true),
        hqProvider,
        FLAGS_cert,
        FLAGS_key,
        fizz::server::ClientAuthMode::None,
        quic::samples::kDefaultSupportedAlpns);
  } catch (const std::exception& ex) {
    LOG(ERROR) << "Failed to start HTTP/3 server: " << ex.what();
  }

  // --- HTTP/1.1 + HTTP/2 (TLS) via classic HTTPServer (blocks main). ---
  HTTPServer::IPConfig h1(SocketAddress("0.0.0.0", FLAGS_http_port, true),
                          Protocol::HTTP);
  HTTPServer::IPConfig h2(SocketAddress("0.0.0.0", FLAGS_h2_port, true),
                          Protocol::HTTP2);
  wangle::SSLContextConfig sslConfig;
  sslConfig.setCertificate(FLAGS_cert, FLAGS_key, "");
  sslConfig.isDefault = true;
  sslConfig.clientVerification =
      folly::SSLContext::VerifyClientCertificate::DO_NOT_REQUEST;
  sslConfig.setNextProtocols({"h2", "http/1.1"});
  h2.sslConfigs.push_back(sslConfig);

  std::vector<HTTPServer::IPConfig> IPs = {std::move(h1), std::move(h2)};

  HTTPServerOptions options;
  options.threads = threads;
  options.idleTimeout = std::chrono::milliseconds(60000);
  options.shutdownOn = {SIGINT, SIGTERM};
  options.enableContentCompression = false;
  options.handlerFactories =
      RequestHandlerChain().addThen<BaselineHandlerFactory>().build();
  // Increase HTTP/2 flow control from the 64 KB default to 1 MB / 10 MB.
  options.initialReceiveWindow = uint32_t(1 << 20);
  options.receiveStreamWindowSize = uint32_t(1 << 20);
  options.receiveSessionWindowSize = 10 * (1 << 20);

  HTTPServer server(std::move(options));
  server.bind(IPs);
  server.start();
  return 0;
}
