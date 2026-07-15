/*
 * Shared endpoint logic for the HttpArena proxygen engine entries.
 *
 * Implements the arithmetic behind the `baseline` / `pipelined` / `limited-conn`
 * profiles' `/baseline11` (and HTTP/2 `/baseline2`) endpoints:
 *   - GET  -> sum of all integer query-parameter values
 *   - POST -> that sum plus the integer value of the request body
 * See HttpArena docs: test-profiles/h1/isolated/baseline.
 *
 * These helpers depend only on proxygen::HTTPMessage (common to both the classic
 * and coro server APIs) so the same file backs classic_server.cpp and
 * coro_server.cpp.
 */
#pragma once

#include <folly/Conv.h>
#include <folly/String.h>
#include <proxygen/lib/http/HTTPMessage.h>

namespace httparena {

// Sum every query-parameter value that parses as an integer.
inline long long sumQueryParams(const proxygen::HTTPMessage& msg) {
  long long sum = 0;
  for (const auto& [name, value] : msg.getQueryParams()) {
    auto parsed = folly::tryTo<long long>(value);
    if (parsed.hasValue()) {
      sum += parsed.value();
    }
  }
  return sum;
}

// Parse the (whitespace-trimmed) body as a single integer; 0 if not numeric.
inline long long parseBody(folly::StringPiece body) {
  auto parsed = folly::tryTo<long long>(folly::trimWhitespace(body));
  return parsed.hasValue() ? parsed.value() : 0;
}

} // namespace httparena
