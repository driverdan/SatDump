// These tests need POSIX sockets
#include "common/net/udp.h"
#include "dsp/io/udp_source.h"
#include "dsp/ndsp_test_helpers.h"
#include <catch2/catch_test_macros.hpp>

#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

using namespace satdump::ndsp;

namespace
{
    // Ask the kernel for a free UDP port by binding to port 0
    int findFreeUdpPort()
    {
        int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        sockaddr_in addr = {};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = 0;
        bind(s, (sockaddr *)&addr, sizeof(addr));
        socklen_t len = sizeof(addr);
        getsockname(s, (sockaddr *)&addr, &len);
        close(s);
        return ntohs(addr.sin_port);
    }

    // Starts the block on a free port, retrying in case of a race with another process
    template <typename T>
    bool startOnFreePort(std::shared_ptr<UDPSourceBlock<T>> b, int &port)
    {
        for (int attempt = 0; attempt < 10; attempt++)
        {
            port = findFreeUdpPort();
            b->set_cfg("port", port);
            try
            {
                b->start();
                return true;
            }
            catch (std::exception &)
            {
            }
        }
        return false;
    }
} // namespace

TEST_CASE("ndsp UDPSourceBlock outputs one buffer per datagram, sized in samples", "[dsp][io][udp_source]")
{
    auto data = ndsp_test::randomComplex(100, 71);

    auto b = std::make_shared<UDPSourceBlock<complex_t>>();
    ndsp_test::Collector<complex_t> col(b->get_output(0, 4).fifo);
    int port = 0;
    REQUIRE(startOnFreePort(b, port));

    // The socket is bound once start() returned, so the datagram can't be lost to a race
    char address[] = "127.0.0.1";
    net::UDPClient client(address, port);
    client.send((uint8_t *)data.data(), data.size() * sizeof(complex_t));

    bool got = col.waitFor(data.size());
    REQUIRE(ndsp_test::stopBlock(b, true)); // Also checks the receive loop times out and exits with no data
    col.finish();
    REQUIRE(got);

    // size counts samples. It used to be the byte count, 8x too many for complex_t
    auto sizes = col.sizes();
    REQUIRE(sizes.size() == 1);
    CHECK(sizes[0] == data.size());
    auto out = col.data();
    REQUIRE(out.size() == data.size());
    for (size_t i = 0; i < data.size(); i++)
        REQUIRE(ndsp_test::sameBits(out[i], data[i]));
}

TEST_CASE("ndsp UDPSourceBlock stops while no data arrives", "[dsp][io][udp_source]")
{
    auto b = std::make_shared<UDPSourceBlock<uint8_t>>();
    ndsp_test::Collector<uint8_t> col(b->get_output(0, 4).fifo);
    int port = 0;
    REQUIRE(startOnFreePort(b, port));
    std::this_thread::sleep_for(std::chrono::milliseconds(50)); // Several receive timeouts
    CHECK(ndsp_test::stopBlock(b, true));
    col.finish();
    CHECK(col.size() == 0);
}
#endif
