// Enemy animation sync layout table (ENEMY_ANIM 0x35), SSHD 1.0.0. Included by sst_enemy_anim.c.
// One row per enemy profile whose offsets were CONFIRMED live (probe 0060) and in the recompiled
// code (initializeState_*); see docs/enemy-animation-sync.md "Supported profiles". Rows are
// checked by sst_anim_layout_valid() (tests/enemy_anim_test.c); an invalid row is never used.
// Never add a guessed or "inferred" row: the follower calls native setFrame on these offsets.
//
// SST_ANIM_LAYOUT(profile, AnmMdlWrapper, mpStateID, mpOwner, state class, evidence)
SST_ANIM_LAYOUT(0x17e, 0x470, 0x1958, 0x1918, "dAcEbc_c",
                "Bokoblin E_BC: probe 0060 StateID_Standby at +0x1920 (mgr 0x18F8), anmChr_c at +0x4C8; "
                "initializeState_Standby 0x70002A6EB8 calls setAnm on this+0x470")
