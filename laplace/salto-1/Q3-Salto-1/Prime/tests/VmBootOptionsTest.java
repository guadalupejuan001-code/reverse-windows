package com.reversewindows.android;

// The processor identity among the boot options: which values reach the
// machine, and that a value this build does not know is never a guess.
public final class VmBootOptionsTest {
    private static int scenarios;

    private static void check(boolean ok, String what) {
        ++scenarios;
        if (!ok) throw new AssertionError(what);
    }

    private static VmBootOptions options(int identity) {
        return VmBootOptions.fromSettings(true, 8, 0, false, false, false, VmBootOptions.RAM_RULE_SEEDED, 7L,
                "live", VmBootOptions.LAPLACE_ACT, identity);
    }

    public static void main(String[] args) {
        check(VmBootOptions.IDENTITY_CLASSIC == 0 && VmBootOptions.IDENTITY_BORN_TODAY == 4,
                "the levels are the native ones, 0 to 4");
        // Callers that never heard of the identity get the processor of every earlier build.
        check(VmBootOptions.fromSettings(true, 8, 0, false, false, false).processorIdentity() == 0,
                "the shortest form presents the classic processor");
        check(VmBootOptions.fromSettings(true, 8, 0, false, false, false, VmBootOptions.RAM_RULE_PACKED, 0L, "off",
                VmBootOptions.LAPLACE_OFF).processorIdentity() == 0, "the form without an identity presents the classic one");
        for (int level = 0; level <= 4; ++level)
            check(options(level).processorIdentity() == level, "level " + level + " must reach the machine unchanged");
        for (int unknown : new int[]{-1, 5, 99, Integer.MIN_VALUE, Integer.MAX_VALUE})
            check(options(unknown).processorIdentity() == 0, "an unknown saved value must fall back to the classic processor");
        // Nothing else about the options depends on the identity.
        VmBootOptions classic = options(0), today = options(4);
        check(classic.cores() == today.cores() && classic.ramSeed() == today.ramSeed() &&
                classic.laplaceMode() == today.laplaceMode() && classic.etherBranchMode() == today.etherBranchMode() &&
                classic.ramRuleMode() == today.ramRuleMode() && classic.primeRam() == today.primeRam(),
                "the identity must not change any other option");
        for (int bad : new int[]{-1, 5}) {
            boolean refused = false;
            try {
                new VmBootOptions(true, 8, 0, false, false, false, VmBootOptions.RAM_RULE_PACKED, 0L, 1,
                        VmBootOptions.LAPLACE_ACT, bad);
            } catch (IllegalArgumentException expected) {
                refused = true;
            }
            check(refused, "the record must refuse identity " + bad);
        }
        check(!classic.quantumX86(), "the classical engine is the default");
        for (int laplace = 0; laplace <= 2; laplace++)
            for (int id = 0; id < 5; id++)
                for (String branch : new String[]{"live", "off", "default"})
                    for (boolean enabled : new boolean[]{false, true}) {
                        VmBootOptions opt = VmBootOptions.fromSettings(true, 8, 0, false, false, false,
                                VmBootOptions.RAM_RULE_SEEDED, -1L, branch, laplace, id, enabled);
                        check(opt.quantumX86() == enabled && opt.processorIdentity() == id
                                && opt.laplaceMode() == laplace && opt.ramSeed() == -1L
                                && opt.etherBranchMode() == (branch.equals("live") ? 2 : branch.equals("off") ? 0 : 1),
                                "the quantum switch must be independent from other settings");
                    }
        System.out.println("VM_BOOT_OPTIONS_PASS scenarios=" + scenarios);
    }
}
