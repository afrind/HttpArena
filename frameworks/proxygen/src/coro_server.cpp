/*
 * HttpArena engine entry: proxygen-coro (proxygen::coro::HTTPServer).
 *
 * A single coroutine handler served over three listeners that share one
 * HTTPHandler instance:
 *   - HTTP/1.1        on :8080  (profiles baseline, pipelined, limited-conn)
 *   - HTTP/2 cleartext on :8082 (profile baseline-h2c, prior-knowledge)
 *   - HTTP/2 (TLS) + HTTP/3 (QUIC) on :8443 (profiles baseline-h2, baseline-h3)
 *
 * Endpoints match the classic entry:
 *   GET|POST /baseline11, /baseline2 -> text/plain sum (see baseline_logic.h)
 *   GET|POST /pipeline               -> text/plain "ok"
 *   other methods                    -> 405
 */
#include "baseline_logic.h"

#include "proxygen/lib/http/coro/HTTPFixedSource.h"
#include "proxygen/lib/http/coro/server/HTTPServer.h"

#include <folly/init/Init.h>
#include <folly/io/IOBufQueue.h>
#include <folly/portability/Unistd.h>
#include <quic/QuicConstants.h>
#include <quic/state/TransportSettings.h>

#include <thread>
#include <vector>

using namespace proxygen;
using namespace proxygen::coro;

namespace {

HTTPFixedSource* makeTextResponse(uint16_t status, std::string body) {
  auto msg = std::make_unique<HTTPMessage>();
  msg->setStatusCode(status);
  msg->setStatusMessage(HTTPMessage::getDefaultReason(status));
  msg->getHeaders().set(HTTP_HEADER_CONTENT_TYPE, "text/plain");
  return HTTPFixedSource::makeFixedSource(std::move(msg),
                                          folly::IOBuf::copyBuffer(body));
}

class BaselineHandler : public HTTPHandler {
 public:
  folly::coro::Task<HTTPSourceHolder> handleRequest(
      folly::EventBase* /*evb*/,
      HTTPSessionContextPtr /*ctx*/,
      HTTPSourceHolder requestSource) override {
    auto headerEvent = co_await requestSource.readHeaderEvent();
    auto& req = *headerEvent.headers;

    auto method = req.getMethod();
    if (method != HTTPMethod::GET && method != HTTPMethod::HEAD &&
        method != HTTPMethod::POST) {
      // Drain any body so the stream completes cleanly.
      bool eom = headerEvent.eom;
      while (!eom) {
        auto bodyEvent = co_await requestSource.readBodyEvent();
        eom = bodyEvent.eom;
      }
      co_return makeTextResponse(405, "Method Not Allowed");
    }

    auto path = req.getPathAsStringPiece().str();
    long long sum = httparena::sumQueryParams(req);

    folly::IOBufQueue body{folly::IOBufQueue::cacheChainLength()};
    bool eom = headerEvent.eom;
    while (!eom) {
      auto bodyEvent = co_await requestSource.readBodyEvent();
      if (bodyEvent.eventType == HTTPBodyEvent::BODY) {
        auto buf = bodyEvent.event.body.move();
        if (buf) {
          body.append(std::move(buf));
        }
      }
      eom = bodyEvent.eom;
    }

    std::string out;
    if (path == "/pipeline") {
      out = "ok";
    } else {
      if (!body.empty()) {
        auto buf = body.move();
        buf->coalesce();
        sum += httparena::parseBody(folly::StringPiece{
            reinterpret_cast<const char*>(buf->data()), buf->length()});
      }
      out = folly::to<std::string>(sum);
    }
    co_return makeTextResponse(200, std::move(out));
  }
};

// HTTP/2 flow-control and stream settings shared by all listeners.
void tuneHttpSettings(HTTPServer::Config& cfg) {
  cfg.sessionConfig.settings = {
      {proxygen::SettingsId::MAX_HEADER_LIST_SIZE, 32 * 1024},
      {proxygen::SettingsId::HEADER_TABLE_SIZE, 4096},
      {proxygen::SettingsId::MAX_FRAME_SIZE, 16384},
      {proxygen::SettingsId::MAX_CONCURRENT_STREAMS, 1024}};
  cfg.sessionConfig.streamFlowControl = 1 << 20;      // 1 MB
  cfg.sessionConfig.connFlowControl = 10 * (1 << 20); // 10 MB
}

// QUIC transport tuning, mirroring proxygen/lib/http/coro/benchmark.
void tuneQuicSettings(quic::TransportSettings& ts) {
  ts.maxNumPTOs = 1000;
  ts.maxCwndInMss = quic::kLargeMaxCwndInMss;
  ts.batchingMode = quic::QuicBatchingMode::BATCHING_MODE_GSO;
  ts.maxBatchSize = 48;
  ts.dataPathType = quic::DataPathType::ContinuousMemory;
  ts.writeConnectionDataPacketsLimit = 48;
}

// Build a server config for a plaintext (TCP) listener speaking `proto`.
HTTPServer::Config makePlaintextConfig(uint16_t port,
                                       std::string proto,
                                       size_t threads) {
  HTTPServer::Config cfg;
  cfg.socketConfig.bindAddress = folly::SocketAddress("0.0.0.0", port);
  cfg.plaintextProtocol = std::move(proto);
  cfg.numIOThreads = threads;
  cfg.shutdownOnSignals = {SIGINT, SIGTERM};
  tuneHttpSettings(cfg);
  return cfg;
}

// Build a server config for TLS (HTTP/2) + optional QUIC (HTTP/3) on `port`.
HTTPServer::Config makeSecureConfig(uint16_t port,
                                    const std::string& cert,
                                    const std::string& key,
                                    bool quic,
                                    size_t threads) {
  HTTPServer::Config cfg;
  cfg.socketConfig.bindAddress = folly::SocketAddress("0.0.0.0", port);
  cfg.numIOThreads = threads;
  cfg.shutdownOnSignals = {SIGINT, SIGTERM};
  tuneHttpSettings(cfg);

  auto tls = HTTPServer::getDefaultTLSConfig();
  tls.setCertificate(cert, key, "");
  cfg.socketConfig.sslContextConfigs.emplace_back(std::move(tls));

  if (quic) {
    cfg.quicConfig = HTTPServer::QuicConfig();
    tuneQuicSettings(cfg.quicConfig->transportSettings);
  }
  return cfg;
}

} // namespace

DEFINE_int32(http_port, 8080, "HTTP/1.1 port");
DEFINE_int32(h2c_port, 8082, "HTTP/2 cleartext port (prior-knowledge)");
DEFINE_int32(secure_port, 8443, "HTTP/2 (TLS) + HTTP/3 (QUIC) port");
DEFINE_string(cert, "/certs/server.crt", "TLS certificate file");
DEFINE_string(key, "/certs/server.key", "TLS private key file");
DEFINE_int32(threads, 0, "IO threads per listener (<=0 => number of cores)");

int main(int argc, char** argv) {
  folly::Init init(&argc, &argv);

  size_t threads = FLAGS_threads > 0
                       ? static_cast<size_t>(FLAGS_threads)
                       : static_cast<size_t>(sysconf(_SC_NPROCESSORS_ONLN));

  auto handler = std::make_shared<BaselineHandler>();

  std::vector<HTTPServer::Config> configs;
  configs.push_back(
      makePlaintextConfig(FLAGS_http_port, "http/1.1", threads));
  configs.push_back(makePlaintextConfig(FLAGS_h2c_port, "h2", threads));
  configs.push_back(makeSecureConfig(
      FLAGS_secure_port, FLAGS_cert, FLAGS_key, /*quic=*/true, threads));

  // Each HTTPServer::start() blocks its thread; run all but the last on their
  // own threads and the last on main.
  std::vector<std::thread> threadsPool;
  std::vector<std::unique_ptr<HTTPServer>> servers;
  for (auto& cfg : configs) {
    servers.push_back(std::make_unique<HTTPServer>(std::move(cfg), handler));
  }
  for (size_t i = 0; i + 1 < servers.size(); ++i) {
    HTTPServer* s = servers[i].get();
    threadsPool.emplace_back([s]() { s->start(); });
  }
  servers.back()->start();

  for (auto& t : threadsPool) {
    t.join();
  }
  return 0;
}
