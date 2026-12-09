// Single-threaded wiring of core + wrapper objects for deterministic ControlLoop / ServiceCore tests.
#pragma once

#include <memory>

#include "CallerAuth.h"
#include "ClientRegistry.h"
#include "Config.h"
#include "ControlLoop.h"
#include "Fakes.h"
#include "Heartbeat.h"
#include "LinkManager.h"
#include "PowerMachine.h"
#include "ServiceCore.h"
#include "SuspendWakeLock.h"
#include "WrapperConfig.h"

namespace rig {

struct Loop {
    fake::Clock clock;
    fake::Logger log;
    fake::Port port;
    fake::SuspendBackend backend;
    fake::Platform platform;
    fake::Waiter waiter;
    fytmcud::ClientRegistry clients{fytmcud::kMaxClients, fytmcud::kReverseCamReservedSlots, fytmcud::kDomainReverseCam};
    fytmcud::RestartBridge bridge{[](const std::string&) { return 0; }, log, false};
    fytmcud::SuspendWakeLock wl{backend, fytmcud::kAccWakeLock, bridge, log, [this] { waiter.wake(); }};
    fytmcu::PowerMachine pm{{clock, port, wl, platform, log, &clients, nullptr}, fytmcu::TimingConfig{},
                            fytmcu::Settings{}};
    fytmcu::Heartbeat hb{port, log, [this] { return pm.txEnabled(); }, [this] { waiter.wake(); }};
    fytmcud::LinkManager link{port, log, [this] { pm.onPortOpened(); }, [this] { pm.onPortClosed(); }};
    int aborts = 0;
    int afterIterations = 0;
    fytmcud::ControlLoop loop{{clock, waiter, pm, link, hb, wl, log, [this] { ++aborts; }, nullptr,
                               [this] { ++afterIterations; }},
                              fytmcud::kControlQueueLimit};
    fytmcud::CallerAuth auth{false};
    fytmcud::ServiceCore service{auth, loop, pm, clients, log, 50};

    Loop() {
        pm.start();
        link.openInitial(clock.boottimeMs());
        hb.start(clock.boottimeMs(), clock.monotonicMs());
    }
};

}  // namespace rig
