// What a WebSocket says when the server on the other end goes away. React
// Native's own client logged the failed read and stopped, so JS never saw
// `onclose` and an app waiting on it to reconnect waited forever (Cutloop lost
// its daemon that way on every restart). See core/WebSocketClient.cpp.

#include "TestHarness.h"

#include <react/http/platform/cxx/WebSocketClient.h>

#include <boost/asio.hpp>
#include <boost/beast/websocket.hpp>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

namespace {

namespace asio = boost::asio;
using tcp = asio::ip::tcp;

struct Events {
  std::mutex mutex;
  std::condition_variable changed;
  bool connected = false;
  int closed = 0;
};

} // namespace

TEST(websocket_reports_closed_once_when_the_server_goes_away) {
  asio::io_context io;
  tcp::acceptor acceptor(io, tcp::endpoint(asio::ip::make_address("127.0.0.1"), 0));
  const auto port = acceptor.local_endpoint().port();

  // Accept one socket, finish the handshake, then drop the connection with no
  // close frame: what a killed process's socket does.
  std::thread server([&] {
    tcp::socket socket(io);
    acceptor.accept(socket);
    boost::beast::websocket::stream<tcp::socket> ws(std::move(socket));
    ws.accept();
    ws.next_layer().close();
  });

  Events events;
  {
    facebook::react::WebSocketClient client;
    client.setOnClosedCallback([&](const std::string&) {
      std::lock_guard<std::mutex> lock(events.mutex);
      ++events.closed;
      events.changed.notify_all();
    });
    client.connect("ws://127.0.0.1:" + std::to_string(port), [&](bool ok, const std::string&) {
      std::lock_guard<std::mutex> lock(events.mutex);
      events.connected = ok;
      events.changed.notify_all();
    });

    {
      std::unique_lock<std::mutex> lock(events.mutex);
      EXPECT(events.changed.wait_for(lock, std::chrono::seconds(5),
                                     [&] { return events.closed > 0; }));
      EXPECT(events.connected);
    }
    server.join();

    // What WebSocketModule does when JS closes it afterwards: no second
    // report, and it returns rather than hanging on the I/O thread.
    client.close("closed by the test");
  }
  EXPECT_EQ(events.closed, 1);
}

// --- Clients that finished hold nothing ---------------------------------------
//
// What they hold the client to is what React Native's WebSocketModule does with
// it. The module frees a client only when JS calls close(), and JS skips that
// for a socket that is already closed: one that failed to connect, or one the
// server hung up on. Those clients stay alive for the life of the app, so a
// finished client must hold nothing that runs out -- no thread, no file
// descriptor. Launchbay's app retried a stopped daemon every two seconds and
// opened a socket per job log; after ten days it held 62 such clients, each with
// its own io_context (a kqueue) and thread, and the next socket's kqueue failed
// inside a noexcept constructor, which aborted the app.
//
// POSIX only: the counts come from fcntl and the platform's thread list.

#if defined(__APPLE__) || defined(__linux__)



#include <boost/asio.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/websocket.hpp>

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if defined(__APPLE__)
#include <mach/mach.h>
#endif
#if defined(__linux__)
#include <dirent.h>
#endif

namespace leak_tests {

using facebook::react::WebSocketClient;
namespace net = boost::asio;
namespace ws = boost::beast::websocket;

int openFileDescriptors() {
  int count = 0;
  for (int fd = 0; fd < 4096; ++fd) {
    if (fcntl(fd, F_GETFD) != -1) {
      ++count;
    }
  }
  return count;
}

int threadCount() {
#if defined(__APPLE__)
  thread_act_array_t threads;
  mach_msg_type_number_t count = 0;
  if (task_threads(mach_task_self(), &threads, &count) != KERN_SUCCESS) {
    return -1;
  }
  for (mach_msg_type_number_t i = 0; i < count; ++i) {
    mach_port_deallocate(mach_task_self(), threads[i]);
  }
  vm_deallocate(
      mach_task_self(),
      reinterpret_cast<vm_address_t>(threads),
      count * sizeof(thread_act_t));
  return static_cast<int>(count);
#else
  int count = 0;
  if (DIR *dir = opendir("/proc/self/task")) {
    while (dirent *entry = readdir(dir)) {
      if (entry->d_name[0] != '.') {
        ++count;
      }
    }
    closedir(dir);
  }
  return count;
#endif
}

// Counts that settle: a thread that's leaving, or a socket the kernel is still
// tearing down, shouldn't fail the test, so take the lowest of a few readings.
int settled(int (*measure)()) {
  int lowest = measure();
  for (int i = 0; i < 20; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
    lowest = std::min(lowest, measure());
  }
  return lowest;
}

// Waits until `done` is true or two seconds pass.
bool waitFor(const std::atomic<bool> &done) {
  for (int i = 0; i < 400 && !done; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return done;
}

// A port nothing listens on: bound, then closed again.
unsigned short closedPort() {
  net::io_context ctx;
  net::ip::tcp::acceptor acceptor(ctx, {net::ip::make_address("127.0.0.1"), 0});
  auto port = acceptor.local_endpoint().port();
  acceptor.close();
  return port;
}

// A WebSocket server on 127.0.0.1 that, for every client, completes the
// handshake, optionally sends one message, then either hangs up or waits for
// the client to close.
class Server {
 public:
  explicit Server(std::string greeting, bool hangUp)
      : greeting_(std::move(greeting)), hangUp_(hangUp) {
    thread_ = std::thread([this] { run(); });
  }
  ~Server() {
    stopping_ = true;
    // Closing the acceptor from this thread doesn't interrupt a blocking
    // accept() on Linux (it does on macOS), so wake it with a connection of
    // our own; the loop sees stopping_ and returns.
    {
      net::io_context ctx;
      net::ip::tcp::socket wake(ctx);
      boost::system::error_code ignored;
      wake.connect(acceptor_.local_endpoint(), ignored);
    }
    thread_.join();
    boost::system::error_code ignored;
    acceptor_.close(ignored);
  }
  std::string url() const {
    return "ws://127.0.0.1:" + std::to_string(acceptor_.local_endpoint().port()) + "/";
  }

 private:
  void run() {
    while (!stopping_) {
      net::ip::tcp::socket socket(ctx_);
      boost::system::error_code ec;
      acceptor_.accept(socket, ec);
      if (ec || stopping_) {
        return;
      }
      try {
        ws::stream<net::ip::tcp::socket> stream(std::move(socket));
        stream.accept();
        if (!greeting_.empty()) {
          stream.write(net::buffer(greeting_));
        }
        if (hangUp_) {
          stream.next_layer().close();
        } else {
          boost::beast::flat_buffer buffer;
          stream.read(buffer, ec); // until the client closes
        }
      } catch (const std::exception &) {
        // A client that went away mid-handshake; the next accept carries on.
      }
    }
  }

  net::io_context ctx_;
  net::ip::tcp::acceptor acceptor_{ctx_, {net::ip::make_address("127.0.0.1"), 0}};
  std::string greeting_;
  bool hangUp_;
  std::atomic<bool> stopping_{false};
  std::thread thread_;
};

} // namespace leak_tests

using namespace leak_tests;

TEST(websocket_clients_that_failed_to_connect_hold_no_thread_or_descriptor) {
  const auto port = closedPort();
  const int threadsBefore = settled(threadCount);
  const int fdsBefore = settled(openFileDescriptors);

  // Kept alive and never closed, as WebSocketModule keeps a failed socket.
  std::vector<std::unique_ptr<WebSocketClient>> clients;
  std::atomic<int> failed{0};
  for (int i = 0; i < 150; ++i) {
    auto client = std::make_unique<WebSocketClient>();
    client->connect(
        "ws://127.0.0.1:" + std::to_string(port) + "/",
        [&failed](bool connected, const std::string &) {
          if (!connected) {
            ++failed;
          }
        });
    clients.push_back(std::move(client));
  }
  for (int i = 0; i < 1000 && failed < 150; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_EQ(failed.load(), 150);

  EXPECT(settled(threadCount) - threadsBefore <= 2);
  EXPECT(settled(openFileDescriptors) - fdsBefore <= 4);
}

TEST(websocket_clients_the_server_hung_up_on_hold_no_thread_or_descriptor) {
  Server server("", /*hangUp=*/true);
  const int threadsBefore = settled(threadCount);
  const int fdsBefore = settled(openFileDescriptors);

  std::vector<std::unique_ptr<WebSocketClient>> clients;
  for (int i = 0; i < 60; ++i) {
    auto client = std::make_unique<WebSocketClient>();
    auto closed = std::make_shared<std::atomic<bool>>(false);
    client->setOnClosedCallback([closed](const std::string &) { *closed = true; });
    client->connect(server.url());
    EXPECT(waitFor(*closed));
    clients.push_back(std::move(client));
  }

  EXPECT(settled(threadCount) - threadsBefore <= 2);
  EXPECT(settled(openFileDescriptors) - fdsBefore <= 4);
}

TEST(a_websocket_client_receives_a_message_and_closes) {
  Server server("hello", /*hangUp=*/false);
  WebSocketClient client;
  std::atomic<bool> connected{false};
  std::atomic<bool> received{false};
  std::atomic<bool> closed{false};
  std::mutex mutex;
  std::string message;
  client.setOnMessageCallback([&](const std::string &m) {
    std::lock_guard<std::mutex> lock(mutex);
    message = m;
    received = true;
  });
  client.setOnClosedCallback([&](const std::string &) { closed = true; });
  client.connect(server.url(), [&](bool ok, const std::string &) { connected = ok; });

  EXPECT(waitFor(connected));
  EXPECT(waitFor(received));
  {
    std::lock_guard<std::mutex> lock(mutex);
    EXPECT_EQ(message, std::string("hello"));
  }
  client.close("done");
  EXPECT(closed.load());
}

#endif
