package com.reversewindows.android;

public final class VmSessionSettingsTest {
    private static void need(boolean ok, String message) {
        if (!ok) throw new AssertionError(message);
    }

    public static void main(String[] args) {
        VmSessionClock clock = new VmSessionClock();
        clock.reset(100, true, true);
        clock.change(600, true, false);
        clock.change(1500, false, false);
        clock.change(5000, false, true);
        need(clock.activeAt(5500) == 1400, "Pause excludes wall time from the resumed counter");
        need(clock.backgroundAt(5500) == 900, "Only resumed time away from the console counts");
        clock.change(6000, true, true);
        need(clock.activeAt(6200) == 1600 && clock.backgroundAt(6200) == 900, "Returning keeps both counters");
        clock.reset(7000, false, true);
        need(clock.activeAt(7100) == 0 && clock.backgroundAt(7100) == 0, "New sessions have independent timers");

        VmBootOptions chosen = VmBootOptions.fromSettings(true, 4, 512, true, true, true);
        need(chosen.primeRam() && chosen.cores() == 4 && chosen.residentCeiling() == (512L << 20),
                "RAM ceiling is physical and uses MiB while guest topology stays explicit");
        VmBootOptions fallback = VmBootOptions.fromSettings(true, -1, 99, false, false, false);
        need(fallback.cores() == 8 && fallback.residentCeiling() == 0,
                "Unsupported preferences use the 8-core automatic profile");
        need(chosen.sataAhci() && !fallback.sataAhci(), "The storage controller follows the selected mode");
        need(chosen.extendedRtc() && !fallback.extendedRtc(), "The RTC follows the selected clock profile");
        need(chosen.etherBranchMode() == 1, "Compilation prepares the two Ether paths by default");
        need(VmBootOptions.fromSettings(true, 8, 0, false, false, false,
                VmBootOptions.RAM_RULE_SEEDED, 0, "live").etherBranchMode() == 2, "Live mode is selectable");
        need(VmBootOptions.fromSettings(true, 8, 0, false, false, false,
                VmBootOptions.RAM_RULE_SEEDED, 0, "off").etherBranchMode() == 0, "Ether paths can be disabled");
        System.out.println("VM_SESSION_SETTINGS_PASS background_clock=1 pause=1 topology=1 ceiling=1 rtc=1");
    }
}
