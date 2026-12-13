//------------------------------------------------------------------------------
/**
 * @file kernel_service_manager_test.cpp
 * @brief Host tests for the static ServiceManager: registration rules, bring-up
 *        order, failure unwinding, shutdown order and health reporting.
 */
#include <doctest.h>

#include <cstring>

#include "kernel/service_manager.h"
#include "service.h"

namespace {

/** Records lifecycle calls as two-character tags ("ai" = alpha init). */
struct Trace {
    char     text[64] = {};
    uint32_t len      = 0;

    void add(char c)
    {
        if (len < sizeof text - 1u) text[len++] = c;
    }

    bool is(const char* expected) const { return std::strcmp(text, expected) == 0; }
};

class Probe final : public Service {
public:
    Probe(Trace& trace, const char* name, bool init_ok = true, bool start_ok = true)
        : trace_(trace), name_(name), init_ok_(init_ok), start_ok_(start_ok)
    {
    }

    const char* name() const override { return name_; }

    bool init() noexcept override
    {
        trace_.add(name_[0]);
        trace_.add('i');
        return init_ok_;
    }

    bool start() noexcept override
    {
        trace_.add(name_[0]);
        trace_.add('s');
        return start_ok_;
    }

    void stop() noexcept override
    {
        trace_.add(name_[0]);
        trace_.add('x');
    }

    bool healthy() const noexcept override { return healthy_; }

    bool healthy_ = true;

private:
    Trace&      trace_;
    const char* name_;
    bool        init_ok_;
    bool        start_ok_;
};

using State = kernel::ServiceManager::State;

} // namespace

TEST_CASE("ServiceManager registers services in order")
{
    kernel::ServiceManager mgr;
    Trace trace;
    Probe alpha(trace, "alpha");
    Probe beta(trace, "beta");

    CHECK(mgr.count() == 0u);
    CHECK(mgr.failed_index() == -1);
    CHECK(mgr.add(alpha));
    CHECK(mgr.add(beta, 1u << 0));
    CHECK(mgr.count() == 2u);
    CHECK(std::strcmp(mgr.name(0), "alpha") == 0);
    CHECK(std::strcmp(mgr.name(1), "beta") == 0);
    CHECK(mgr.name(2)[0] == '\0');
    CHECK(mgr.state(0) == State::Registered);
    CHECK(mgr.state(2) == State::Empty);
    CHECK(mgr.service(0) == &alpha);
    CHECK(mgr.service(2) == nullptr);
}

TEST_CASE("ServiceManager rejects invalid registrations")
{
    kernel::ServiceManager mgr;
    Trace trace;
    Probe alpha(trace, "alpha");
    Probe beta(trace, "beta");

    CHECK(mgr.add(alpha));
    CHECK_FALSE(mgr.add(alpha));          // duplicate
    CHECK_FALSE(mgr.add(beta, 1u << 5));  // dependency on a not-yet-added slot
    CHECK(mgr.count() == 1u);
    CHECK(mgr.add(beta));                 // retry without the bad mask
}

TEST_CASE("ServiceManager rejects overflow")
{
    kernel::ServiceManager mgr;
    Trace trace;
    Probe probes[] = {
        {trace, "s0"},  {trace, "s1"},  {trace, "s2"},  {trace, "s3"},
        {trace, "s4"},  {trace, "s5"},  {trace, "s6"},  {trace, "s7"},
        {trace, "s8"},  {trace, "s9"},  {trace, "s10"}, {trace, "s11"},
        {trace, "s12"},
    };

    for (uint8_t i = 0; i < kernel::ServiceManager::kMaxServices; ++i) {
        CHECK(mgr.add(probes[i]));
    }
    CHECK(mgr.count() == kernel::ServiceManager::kMaxServices);
    CHECK_FALSE(mgr.add(probes[kernel::ServiceManager::kMaxServices]));
}

TEST_CASE("bring_up initialises then starts services in registration order")
{
    kernel::ServiceManager mgr;
    Trace trace;
    Probe alpha(trace, "alpha");
    Probe beta(trace, "beta");

    REQUIRE(mgr.add(alpha));
    REQUIRE(mgr.add(beta, 1u << 0));
    CHECK(mgr.bring_up());
    CHECK(trace.is("aiasbibs"));
    CHECK(mgr.state(0) == State::Running);
    CHECK(mgr.state(1) == State::Running);
    CHECK(mgr.healthy());
    CHECK(mgr.failed_index() == -1);
}

TEST_CASE("init failure unwinds the services already started")
{
    kernel::ServiceManager mgr;
    Trace trace;
    Probe alpha(trace, "alpha");
    Probe beta(trace, "beta", false);

    REQUIRE(mgr.add(alpha));
    REQUIRE(mgr.add(beta, 1u << 0));
    CHECK_FALSE(mgr.bring_up());
    CHECK(trace.is("aiasbiax"));   // beta's init failed, alpha stopped
    CHECK(mgr.failed_index() == 1);
    CHECK(mgr.state(0) == State::Registered);
    CHECK(mgr.state(1) == State::Failed);
    CHECK_FALSE(mgr.healthy());
}

TEST_CASE("start failure stops the failed service and blocks dependants")
{
    kernel::ServiceManager mgr;
    Trace trace;
    Probe alpha(trace, "alpha", true, false);
    Probe beta(trace, "beta");

    REQUIRE(mgr.add(alpha));
    REQUIRE(mgr.add(beta, 1u << 0));   // depends on alpha
    CHECK_FALSE(mgr.bring_up());
    CHECK(trace.is("aiasax"));         // beta never initialised
    CHECK(mgr.failed_index() == 0);
    CHECK(mgr.state(0) == State::Failed);
    CHECK(mgr.state(1) == State::Registered);
}

TEST_CASE("shut_down stops running services in reverse order")
{
    kernel::ServiceManager mgr;
    Trace trace;
    Probe alpha(trace, "alpha");
    Probe beta(trace, "beta");
    Probe gamma(trace, "gamma");

    REQUIRE(mgr.add(alpha));
    REQUIRE(mgr.add(beta, 1u << 0));
    REQUIRE(mgr.add(gamma, (1u << 0) | (1u << 1)));
    REQUIRE(mgr.bring_up());
    mgr.shut_down();
    CHECK(trace.is("aiasbibsgigsgxbxax"));
}

TEST_CASE("shut_down is idempotent and bring_up can run again")
{
    kernel::ServiceManager mgr;
    Trace trace;
    Probe alpha(trace, "alpha");
    Probe beta(trace, "beta");

    REQUIRE(mgr.add(alpha));
    REQUIRE(mgr.add(beta, 1u << 0));
    REQUIRE(mgr.bring_up());
    mgr.shut_down();
    mgr.shut_down();
    CHECK(trace.is("aiasbibs" "bxax"));
    CHECK(mgr.state(0) == State::Registered);
    CHECK(mgr.state(1) == State::Registered);

    trace = Trace{};
    CHECK(mgr.bring_up());
    CHECK(trace.is("aiasbibs"));
}

TEST_CASE("healthy follows running state and service health")
{
    kernel::ServiceManager mgr;
    Trace trace;
    Probe alpha(trace, "alpha");

    REQUIRE(mgr.add(alpha));
    CHECK_FALSE(mgr.healthy());   // not running yet

    alpha.healthy_ = false;
    REQUIRE(mgr.bring_up());
    CHECK_FALSE(mgr.healthy());

    alpha.healthy_ = true;
    CHECK(mgr.healthy());

    mgr.shut_down();
    CHECK_FALSE(mgr.healthy());
}
