package com.reversewindows.android;

record VmBootOptions(boolean primeRam, int cores, long residentCeiling, boolean sataAhci,
                     boolean secureBootPolicy, boolean extendedRtc, int ramRuleMode, long ramSeed,
                     int etherBranchMode, int laplaceMode, int processorIdentity, boolean quantumX86) {
    static final int RAM_RULE_PACKED = 0;
    static final int RAM_RULE_SEEDED = 1;
    // Laplace in every vCPU. OFF dispatches exactly as alpha v1; OBSERVE
    // proves closed cycles and only counts them; ACT also hands the turn over
    // or retires the cycles that fit in a grant in closed form.
    static final int LAPLACE_OFF = 0;
    static final int LAPLACE_OBSERVE = 1;
    static final int LAPLACE_ACT = 2;
    static final String LAPLACE_PREF = "laplace_mode";
    static final String QUANTUM_X86_PREF = "quantum_x86";
    // How the processor presents itself to Windows. It is always a physical
    // processor. Each level keeps the promises of the ones below it, so a boot
    // that stops can step down one level: 0 is the 2008 processor of every
    // earlier build; 1 adds that it does not leak across privilege and moves
    // blocks with one instruction; 2 that its counter is steady; 3 that its
    // timers never sleep; 4 a signature and firmware date of today.
    static final int IDENTITY_CLASSIC = 0;
    static final int IDENTITY_BORN_TODAY = 4;
    static final String IDENTITY_PREF = "processor_identity";
    static final String ETHER_BRANCH_MODE_EXTRA = "com.reversewindows.android.ETHER_SUPERPOSITION";

    VmBootOptions(boolean primeRam, int cores, long residentCeiling, boolean sataAhci,
                  boolean secureBootPolicy, boolean extendedRtc, int ramRuleMode, long ramSeed,
                  int etherBranchMode, int laplaceMode, int processorIdentity) {
        this(primeRam, cores, residentCeiling, sataAhci, secureBootPolicy, extendedRtc, ramRuleMode,
                ramSeed, etherBranchMode, laplaceMode, processorIdentity, false);
    }

    VmBootOptions {
        if (ramRuleMode != RAM_RULE_PACKED && ramRuleMode != RAM_RULE_SEEDED)
            throw new IllegalArgumentException("Selecciona QRAM compacta o generada por semilla.");
        if (laplaceMode != LAPLACE_OFF && laplaceMode != LAPLACE_OBSERVE && laplaceMode != LAPLACE_ACT)
            throw new IllegalArgumentException("Selecciona Laplace activo, solo observación o apagado.");
        if (processorIdentity < IDENTITY_CLASSIC || processorIdentity > IDENTITY_BORN_TODAY)
            throw new IllegalArgumentException("Selecciona una identidad de procesador entre 0 y 4.");
        // Every long bit pattern is a valid unsigned 64-bit seed, including
        // values represented as negative signed Java longs. Do not narrow it.
    }

    static VmBootOptions fromSettings(boolean primeRam, int cores, int residentMiB, boolean sataAhci,
                                      boolean secureBootPolicy, boolean extendedRtc) {
        return fromSettings(primeRam, cores, residentMiB, sataAhci, secureBootPolicy, extendedRtc,
                RAM_RULE_PACKED, 0);
    }

    static VmBootOptions fromSettings(boolean primeRam, int cores, int residentMiB, boolean sataAhci,
                                      boolean secureBootPolicy, boolean extendedRtc,
                                      int ramRuleMode, long ramSeed) {
        return fromSettings(primeRam, cores, residentMiB, sataAhci, secureBootPolicy, extendedRtc,
                ramRuleMode, ramSeed, null);
    }

    static VmBootOptions fromSettings(boolean primeRam, int cores, int residentMiB, boolean sataAhci,
                                      boolean secureBootPolicy, boolean extendedRtc,
                                      int ramRuleMode, long ramSeed, String branchMode) {
        return fromSettings(primeRam, cores, residentMiB, sataAhci, secureBootPolicy, extendedRtc,
                ramRuleMode, ramSeed, branchMode, LAPLACE_ACT);
    }

    static VmBootOptions fromSettings(boolean primeRam, int cores, int residentMiB, boolean sataAhci,
                                      boolean secureBootPolicy, boolean extendedRtc,
                                      int ramRuleMode, long ramSeed, String branchMode, int laplaceMode) {
        return fromSettings(primeRam, cores, residentMiB, sataAhci, secureBootPolicy, extendedRtc,
                ramRuleMode, ramSeed, branchMode, laplaceMode, IDENTITY_CLASSIC);
    }

    static VmBootOptions fromSettings(boolean primeRam, int cores, int residentMiB, boolean sataAhci,
                                      boolean secureBootPolicy, boolean extendedRtc,
                                      int ramRuleMode, long ramSeed, String branchMode, int laplaceMode,
                                      int processorIdentity) {
        return fromSettings(primeRam, cores, residentMiB, sataAhci, secureBootPolicy, extendedRtc,
                ramRuleMode, ramSeed, branchMode, laplaceMode, processorIdentity, false);
    }

    static VmBootOptions fromSettings(boolean primeRam, int cores, int residentMiB, boolean sataAhci,
                                      boolean secureBootPolicy, boolean extendedRtc,
                                      int ramRuleMode, long ramSeed, String branchMode, int laplaceMode,
                                      int processorIdentity, boolean quantumX86) {
        int supportedCores = cores == 2 || cores == 4 ? cores : 8;
        long ceiling = switch (residentMiB) {
            case 512, 1024, 2048 -> (long) residentMiB << 20;
            default -> 0;
        };
        int selectedMode = "live".equals(branchMode) ? 2 : "off".equals(branchMode) ? 0 : 1;
        int laplace = laplaceMode == LAPLACE_OFF || laplaceMode == LAPLACE_OBSERVE ? laplaceMode : LAPLACE_ACT;
        // A value saved by another build that this one does not know is the
        // processor of every earlier build, never a guess.
        int identity = processorIdentity >= IDENTITY_CLASSIC && processorIdentity <= IDENTITY_BORN_TODAY
                ? processorIdentity : IDENTITY_CLASSIC;
        return new VmBootOptions(primeRam, supportedCores, ceiling, sataAhci, secureBootPolicy, extendedRtc,
                ramRuleMode, ramSeed, selectedMode, laplace, identity, quantumX86);
    }

    static long parseRamSeed(String text) {
        if (text == null) throw new IllegalArgumentException("La semilla hexadecimal no puede ser nula.");
        String value = text.trim();
        if (value.isEmpty()) return 0;
        if (value.startsWith("0x") || value.startsWith("0X")) value = value.substring(2);
        if (!value.matches("[0-9a-fA-F]{1,16}"))
            throw new IllegalArgumentException("Usa entre 1 y 16 dígitos hexadecimales, sin signo; vacío equivale a 0.");
        return Long.parseUnsignedLong(value, 16);
    }

    static String formatRamSeed(long seed) {
        String value = Long.toUnsignedString(seed, 16);
        return "0000000000000000".substring(value.length()) + value;
    }
}
