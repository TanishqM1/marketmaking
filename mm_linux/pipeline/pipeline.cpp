/*
 * pipeline: Pipeline implementation (see pipeline.hpp for the flow).
 *
 *   each thread body:  pin_current_thread(core) -> name_current_thread(name) -> loop
 */
#include "pipeline/pipeline.hpp"

#include "hot/hot_loop.hpp"
#include "input/io_loop.hpp"
#include "platform/thread.hpp"

#include <stop_token>

namespace mm::pipeline
{
    // given metadata about the setup, as well as the core we want for IO and HOT:
    // create, pin, name the IO thread, and setup its alerting to m_io_alert.
Pipeline::Pipeline(input::UDP_Receiver& receiver, ring::PacketRing& ring, book::Market& market, unsigned io_core,
                   unsigned hot_core)
{
    m_io_thread = std::jthread{[&receiver, &ring, io_core](std::stop_token stop) {
        platform::pin_current_thread(io_core);
        platform::name_current_thread("IO_THREAD");
        input::io_loop(receiver, ring, stop);
    }};
    // create, pin, and name the HOT thread.
    m_hot_thread = std::jthread{[&ring, &market, hot_core](std::stop_token stop) {
        platform::pin_current_thread(hot_core);
        platform::name_current_thread("HOT_LOOP_THREAD");
        hot::hot_loop(ring, market, stop);
    }};
}

// when we want to kill our process, we run stop() on the pipeline, which stops and JOINS the threads. then, we return
// the metadat we collected (the alerts & bad packets).
void Pipeline::stop()
{
    m_io_thread.request_stop();
    m_io_thread.join();
    m_hot_thread.request_stop();
    m_hot_thread.join();
}
} // namespace mm::pipeline
