// React Native's boost::beast websocket client
// (ReactCxxPlatform/react/http/platform/cxx/WebSocketClient.cpp, upstream
// 92cd588a5c4), compiled in its place with two changes:
//
// 1. A read that fails reports the socket closed. Upstream logs the error and
//    returns, so a server that goes away (killed, restarted) never reaches JS
//    as `onclose`, and an app waiting on that to reconnect waits forever.
//
// 2. Every client shares one io_context and one I/O thread, and a connection
//    that ends closes its socket at once. Upstream gives each client its own
//    io_context (a kqueue or epoll descriptor) and thread, released only by
//    close(). WebSocketModule calls close() only when JS does, and JS skips it
//    for a socket that is already closed -- one that failed to connect or that
//    the server hung up on -- so those clients live as long as the app, each
//    holding a thread and descriptors. Launchbay's app held 62 after ten days
//    of job logs and daemon restarts, until creating the next io_context
//    failed inside the noexcept constructor and aborted the app. Now a client
//    that has finished holds nothing but its own small object.
//
// Everything else is upstream's; diff against that file before changing it.
// See cmake/ReactNativeCore.cmake and tests/test_websocket_client.cpp.
//
// Upstream licence follows.

/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include <react/http/platform/cxx/WebSocketClient.h>

#include <boost/beast/core.hpp>
#include <boost/beast/websocket.hpp>
#include <folly/Synchronized.h>
#include <folly/Uri.h>
#include <folly/system/ThreadName.h>
#include <react/debug/react_native_assert.h>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <queue>

namespace facebook::react {

namespace {

// The io_context and thread every client runs on. Made on first use and never
// destroyed: the thread runs for the rest of the process, so tearing it down
// in a static destructor could only race the exit.
boost::asio::io_context& sharedIoContext() {
  static auto* context = [] {
    auto* ctx = new boost::asio::io_context();
    // Keeps run() going while no client has work.
    new boost::asio::executor_work_guard<boost::asio::io_context::executor_type>(
        ctx->get_executor());
    std::thread([ctx] {
      folly::setThreadName("WebSocket");
      ctx->run();
    }).detach();
    return ctx;
  }();
  return *context;
}

} // namespace

struct WebSocketClient::Impl final : public std::enable_shared_from_this<Impl> {
  void onResolveCompleted(
      boost::system::error_code ec,
      const boost::asio::ip::tcp::resolver::results_type& results);

  void onConnectionCompleted(boost::system::error_code ec);

  void onHandshakeCompleted(boost::system::error_code ec);

  void listen();

  void write();

  void onConnectCallback(bool connected, const std::string& error);

  // Calls onClosedCallback_ at most once, whichever of close() and a failed
  // read gets there first.
  void reportClosed(const std::string& reason);

  // Closes the TCP socket, giving its descriptor back. For a connection that
  // has ended: one that failed, or one the server closed.
  void releaseSocket();

  // Callbacks and Uri
  OnConnectCallback onConnectCallback_;
  OnClosedCallback onClosedCallback_;
  OnMessageCallback onMessageCallback_;
  std::optional<folly::Uri> uri_;

  // Boost Beast WebSocket Client, on the shared io_context. Handlers hold a
  // strong reference, so an Impl outlives every operation it started.
  boost::asio::ip::tcp::resolver resolver_{sharedIoContext()};
  boost::beast::multi_buffer buffer_;
  folly::Synchronized<
      boost::beast::websocket::stream<boost::asio::ip::tcp::socket>>
      ws_{boost::beast::websocket::stream<boost::asio::ip::tcp::socket>{
          sharedIoContext()}};

  // Input and Output handling
  std::mutex mutexOut_;
  std::queue<std::string> messagesOut_;
  std::atomic<bool> isWriting_{false};
  std::atomic<bool> isConnected_{false};
  std::atomic<bool> isClosing_{false};
  std::atomic<bool> closeReported_{false};
};

WebSocketClient::WebSocketClient() noexcept
    : impl_(std::make_shared<WebSocketClient::Impl>()) {}

WebSocketClient::~WebSocketClient() {
  WebSocketClient::close("Force close as WebSocketClient being destroyed");
}

void WebSocketClient::setOnClosedCallback(
    OnClosedCallback&& callback) noexcept {
  impl_->onClosedCallback_ = std::move(callback);
}

void WebSocketClient::setOnMessageCallback(
    OnMessageCallback&& callback) noexcept {
  impl_->onMessageCallback_ = std::move(callback);
}

void WebSocketClient::connect(
    const std::string& url,
    OnConnectCallback&& callback) {
  if (impl_->uri_) {
    react_native_assert(false && "WebSocketClient::connect() called twice");
    return;
  }

  impl_->onConnectCallback_ = std::move(callback);
  impl_->uri_ = folly::Uri{url};

  // Resolve the domain name
  impl_->resolver_.async_resolve(
      impl_->uri_->hostname(),
      std::to_string(impl_->uri_->port()),
      [impl = impl_](
          boost::system::error_code ec,
          const boost::asio::ip::tcp::resolver::results_type& results) {
        impl->onResolveCompleted(ec, results);
      });
}

void WebSocketClient::close(const std::string& reason) {
  if (impl_->isClosing_.exchange(true)) {
    return;
  }
  impl_->reportClosed(reason);
  impl_->resolver_.cancel();
  auto ws = impl_->ws_.wlock();
  if (ws->is_open()) {
    // The handler keeps the Impl alive until the closing handshake is done,
    // then gives the descriptor back.
    ws->async_close(
        boost::beast::websocket::close_reason(reason),
        [impl = impl_](auto&&) { impl->releaseSocket(); });
  } else {
    boost::system::error_code ignored;
    ws->next_layer().close(ignored);
  }
}

void WebSocketClient::send(const std::string& message) {
  {
    std::lock_guard<std::mutex> lock(impl_->mutexOut_);
    impl_->messagesOut_.emplace(message);
  }
  impl_->write();
}

void WebSocketClient::ping() {
  auto ws = impl_->ws_.wlock();
  // Send a ping message
  ws->async_ping(
      {}, [impl = impl_](boost::beast::error_code ec) {
        if (impl->isClosing_) {
          return;
        }
        if (ec) {
          LOG(ERROR) << "Error pinging websocket: " << ec.message();
          return;
        }
      });
}

void WebSocketClient::Impl::onResolveCompleted(
    boost::system::error_code ec,
    const boost::asio::ip::tcp::resolver::results_type& results) {
  if (ec) {
    // TODO: Handle retry logic here
    onConnectCallback(false, "Failed to resolve host");
    return;
  }
  if (isClosing_) {
    return;
  }

  auto ws = ws_.wlock();
  // Make the connection on the IP address we get from a lookup
  boost::asio::async_connect(
      ws->next_layer(),
      results.begin(),
      results.end(),
      [self = shared_from_this()](
          boost::system::error_code ec, const auto& /*ep*/) {
        self->onConnectionCompleted(ec);
      });
}

void WebSocketClient::Impl::onConnectionCompleted(
    boost::system::error_code ec) {
  if (ec) {
    // TODO: Handle retry logic here
    releaseSocket();
    onConnectCallback(false, "Failed to connect");
    return;
  }

  auto ws = ws_.wlock();
  // https://datatracker.ietf.org/doc/html/rfc6455#section-3:
  // > The "resource-name" (also known as /resource name/ in
  // > https://datatracker.ietf.org/doc/html/rfc6455#section-4.1)
  // > can be constructed by concatenating the following:
  // >
  // > o  "/" if the path component is empty
  // >
  // > o  the path component
  // >
  // > o  "?" if the query component is non-empty
  // >
  // > o  the query component
  auto resourceName = (uri_->path().empty() ? "/" : uri_->path()) +
      (uri_->query().empty() ? "" : "?" + uri_->query());
  // Perform the websocket handshake
  ws->async_handshake(
      uri_->host() +
          (uri_->port() == 0 ? "" : ":" + std::to_string(uri_->port())),
      resourceName,
      [self = shared_from_this()](boost::system::error_code ec) {
        self->onHandshakeCompleted(ec);
      });
}

void WebSocketClient::Impl::onHandshakeCompleted(boost::system::error_code ec) {
  if (ec) {
    // TODO: Handle retry logic here
    releaseSocket();
    onConnectCallback(false, "Failed to handshake");
    return;
  }

  isConnected_ = true;
  onConnectCallback(true, "Connected");

  // Listen for any messages from the server
  listen();

  // Start writing any buffered messages
  write();
}

void WebSocketClient::Impl::listen() {
  if (isClosing_) {
    return;
  }
  auto ws = ws_.wlock();
  ws->async_read(
      buffer_,
      [impl = shared_from_this()](
          boost::beast::error_code ec, std::size_t bytes_transferred) {
        if (impl->isClosing_) {
          return;
        }
        if (ec) {
          // The server closed or went away. JS may never call close() on a
          // socket it already sees closed, so give the descriptor back now.
          impl->releaseSocket();
          impl->reportClosed(ec.message());
          return;
        }
        std::string message(
            boost::beast::buffers_to_string(impl->buffer_.data()));
        if (impl->onMessageCallback_) {
          impl->onMessageCallback_(message);
        }
        impl->buffer_.consume(bytes_transferred);
        impl->listen();
      });
}

void WebSocketClient::Impl::write() {
  if (isClosing_ || !isConnected_) {
    return;
  }
  if (isWriting_.exchange(true)) {
    return;
  }

  std::shared_ptr<std::string> message;
  {
    std::lock_guard<std::mutex> lock(mutexOut_);
    if (messagesOut_.empty()) {
      isWriting_ = false;
      return;
    }
    message = std::make_shared<std::string>(messagesOut_.front());
    messagesOut_.pop();
  }

  auto ws = ws_.wlock();
  ws->async_write(
      boost::beast::net::buffer(*message),
      [message, impl = shared_from_this()](
          boost::beast::error_code ec,
          std::size_t /*bytes_transferred*/) mutable {
        impl->isWriting_ = false;
        if (impl->isClosing_) {
          return;
        }
        if (ec) {
          LOG(ERROR) << "Error writing to websocket: " << ec.message();
        }
        impl->write();
      });
}

void WebSocketClient::Impl::onConnectCallback(
    bool connected,
    const std::string& error) {
  if (onConnectCallback_) {
    onConnectCallback_(connected, error);
  }
}

void WebSocketClient::Impl::releaseSocket() {
  boost::system::error_code ignored;
  ws_.wlock()->next_layer().close(ignored);
}

void WebSocketClient::Impl::reportClosed(const std::string& reason) {
  if (!closeReported_.exchange(true) && onClosedCallback_) {
    onClosedCallback_(reason);
  }
}

WebSocketClientFactory getWebSocketClientFactory() {
  return []() { return std::make_unique<WebSocketClient>(); };
}

} // namespace facebook::react
