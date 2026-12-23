/*
 * test_threads: test-only helpers shared by input_test and pipeline_test.
 *
 *   Sender ............... one UDP socket that sends test packets to 127.0.0.1:port
 *   wait_until(done, s) .. spins until done() is true or s seconds pass -> whether it became true
 *   LoopThread ........... runs a loop (io_loop / hot_loop) on a jthread; stop() requests stop,
 *                          joins and returns the loop's alert
 */
#pragma once

#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <netinet/in.h>
#include <stop_token>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace mm::test
{
class Sender
{
  public:
    Sender() : m_fd{::socket(AF_INET, SOCK_DGRAM, 0)} {}
    ~Sender() { ::close(m_fd); }
    Sender(const Sender&)            = delete;
    Sender& operator=(const Sender&) = delete;

    void send(std::uint16_t port, const std::vector<std::byte>& bytes) const
    {
        sockaddr_in to{};
        to.sin_family      = AF_INET;
        to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        to.sin_port        = htons(port);
        ASSERT_EQ(::sendto(m_fd, bytes.data(), bytes.size(), 0, reinterpret_cast<const sockaddr*>(&to), sizeof(to)),
                  static_cast<ssize_t>(bytes.size()));
    }

  private:
    int m_fd;
};

template <class Done>
bool wait_until(Done done, int seconds)
{
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (std::chrono::steady_clock::now() < deadline)
    {
        if (done())
        {
            return true;
        }
    }
    return false;
}

class LoopThread
{
  public:
    template <class Loop>
    explicit LoopThread(Loop loop)
        : m_thread{[this, loop = std::move(loop)](std::stop_token stop) { m_alert = loop(stop); }}
    {
    }
    LoopThread(const LoopThread&)            = delete;
    LoopThread& operator=(const LoopThread&) = delete;

    bool stop()
    {
        m_thread.request_stop();
        m_thread.join();
        return m_alert;
    }

  private:
    bool         m_alert{false};
    std::jthread m_thread;
};
} // namespace mm::test
