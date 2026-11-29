#include "webserver.h"
#include "logger.h"
#include <vector>
#include <mutex>

// Webserver for stats
namespace webserver
{
    nng_http_server *http_server;
    nng_url *url;
    nng_http_handler *handler;
    nng_http_handler *handler_html;
    nng_http_handler *handler_polarplot;
    nng_http_handler *handler_fft;
    nng_http_handler *handler_schedule;

    bool is_active = false;

    std::mutex request_mutex;

    std::function<std::string()> handle_callback = []() -> std::string
    { return ""; };

    std::function<std::string(std::string)> handle_callback_html = [](std::string) -> std::string
    { return "Please use /api for JSON data"; };

    std::function<std::vector<uint8_t>()> handle_callback_polarplot = []() -> std::vector<uint8_t>
    { return {}; };

    std::function<std::vector<uint8_t>()> handle_callback_fft = []() -> std::vector<uint8_t>
    { return {}; };

    std::function<std::vector<uint8_t>()> handle_callback_schedule = []() -> std::vector<uint8_t>
    { return {}; };

    // Replies with the body returned by get_body. The callbacks are run from nng, which is C:
    // an exception must not unwind through it, so one is turned into a 500 reply instead.
    template <typename F>
    void reply(nng_aio *aio, const char *content_type, F get_body)
    {
        std::lock_guard<std::mutex> lock(request_mutex);

        nng_http_res *res = nullptr;
        try
        {
            auto body = get_body();
            nng_http_res_alloc(&res);
            nng_http_res_copy_data(res, body.data(), body.size());
            nng_http_res_set_header(res, "Content-Type", content_type);
        }
        catch (std::exception &e)
        {
            logger->error("Webserver request failed : %s", e.what());
            nng_http_res_alloc_error(&res, NNG_HTTP_STATUS_INTERNAL_SERVER_ERROR);
        }
        catch (...)
        {
            logger->error("Webserver request failed");
            nng_http_res_alloc_error(&res, NNG_HTTP_STATUS_INTERNAL_SERVER_ERROR);
        }

        nng_aio_set_output(aio, 0, res);
        nng_aio_finish(aio, 0);
    }

    // HTTP Handler for stats
    void http_handle(nng_aio *aio) { reply(aio, "application/json; charset=utf-8", []() { return handle_callback(); }); }

    // HTTP Handler for HTML
    void http_handle_html(nng_aio *aio)
    {
        reply(aio, "text/html; charset=utf-8",
              [aio]()
              {
                  std::string uri = nng_http_req_get_uri((nng_http_req *)nng_aio_get_input(aio, 0));
                  return handle_callback_html(uri);
              });
    }

    bool add_polarplot_handler = false;

    // HTTP Handler for the polar plot
    void http_handle_polarplot(nng_aio *aio) { reply(aio, "image/jpeg", []() { return handle_callback_polarplot(); }); }

    // HTTP Handler for FFT
    void http_handle_fft(nng_aio *aio) { reply(aio, "image/jpeg", []() { return handle_callback_fft(); }); }

    // HTTP Handler for Schedule
    void http_handle_schedule(nng_aio *aio) { reply(aio, "image/jpeg", []() { return handle_callback_schedule(); }); }

    void start(std::string http_server_url)
    {
        http_server_url = "http://" + http_server_url;
        nng_url_parse(&url, http_server_url.c_str());
        nng_http_server_hold(&http_server, url);

        nng_http_handler_alloc(&handler, "/api", http_handle);
        nng_http_handler_set_method(handler, "GET");
        nng_http_server_add_handler(http_server, handler);

        nng_http_handler_alloc(&handler_html, "", http_handle_html);
        nng_http_handler_set_method(handler_html, "GET");
        nng_http_handler_set_tree(handler_html);
        nng_http_server_add_handler(http_server, handler_html);

        if (add_polarplot_handler)
        {
            nng_http_handler_alloc(&handler_polarplot, "/polarplot.jpeg", http_handle_polarplot);
            nng_http_handler_set_method(handler_polarplot, "GET");
            nng_http_server_add_handler(http_server, handler_polarplot);

            nng_http_handler_alloc(&handler_fft, "/fft.jpeg", http_handle_fft);
            nng_http_handler_set_method(handler_fft, "GET");
            nng_http_server_add_handler(http_server, handler_fft);

            nng_http_handler_alloc(&handler_schedule, "/schedule.jpeg", http_handle_schedule);
            nng_http_handler_set_method(handler_schedule, "GET");
            nng_http_server_add_handler(http_server, handler_schedule);
        }

        nng_http_server_start(http_server);
        nng_url_free(url);
        is_active = true;
    }

    void stop()
    {
        if (is_active)
        {
            nng_http_server_stop(http_server);
            nng_http_server_release(http_server);
        }
    }
};
