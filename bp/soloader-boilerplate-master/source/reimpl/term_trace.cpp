/*
 * term_trace.cpp -- log what C++ exception terminates the process.
 *
 * The engine aborts inside __verbose_terminate_handler, so an exception escapes
 * uncaught.  Installing a terminate handler that rethrows it lets us print the
 * actual type/message instead of guessing.
 */

#include <exception>
#include <cstdio>
#include <cstdlib>
#include <cstring>

extern "C" void sc_terminate_log(const char *msg);

static void term_handler()
{
    char buf[256];
    buf[0] = 0;
    if (std::current_exception()) {
        try {
            std::rethrow_exception(std::current_exception());
        } catch (const std::bad_alloc &) {
            std::snprintf(buf, sizeof(buf), "EXCEPTION: std::bad_alloc");
        } catch (const std::exception &e) {
            std::snprintf(buf, sizeof(buf), "EXCEPTION: %s", e.what());
        } catch (...) {
            std::snprintf(buf, sizeof(buf), "EXCEPTION: unknown type");
        }
    } else {
        std::snprintf(buf, sizeof(buf), "EXCEPTION: none (terminate called directly)");
    }
    sc_terminate_log(buf);
}

struct TermInstaller {
    TermInstaller() { std::set_terminate(term_handler); }
};

static TermInstaller g_inst;
