/* The terrain pass's per-section draw loop, side by side at the start of
   .text (Makefile.game: -Wl,--section-ordering-file). It runs once for every
   section drawn, ~300 times a frame, and its code is close to the size of the
   ARM9's instruction cache (8 KB, 4 ways of 64 sets of 32-byte lines): spread
   over the program, its hot lines fell five to eleven at a time into 22 of
   the 64 sets (emulator profile T2), and each turn of the loop fetched them
   from main RAM again. Next to each other they cover each set four or five
   times at most. The functions are the same; only where they sit changes.
   Names the build does not have (inlined, or in ITCM) match nothing. */
.text : {
	*(.text._ZN10RenderList6renderEv .text._ZN10RenderList6renderEv.*)
	*(.text._ZN13WorldRenderer19drawCapturedTerrainEi .text._ZN13WorldRenderer19drawCapturedTerrainEi.*)
	*(.text._Z18renderDrawCapturedRK18RenderCapturedMesh)
	*(.text._ZNK18RenderCapturedMesh5emptyEv)
	*(.text._ZN12_GLOBAL__N_1L20drawCapturedMeshFastERK18RenderCapturedMesh .text._ZN12_GLOBAL__N_1L20drawCapturedMeshFastERK18RenderCapturedMesh.*)
	*(.text._ZZN12_GLOBAL__N_112_GLOBAL__N_1L16dsiDynKeyForDrawEvENKUlllE_clEll*)
	*(.text._ZN12_GLOBAL__N_1L17dsiApplyDrawStateEv .text._ZN12_GLOBAL__N_1L17dsiApplyDrawStateEv.*)
	*(.text.glBindTexture)
	*(.text.DynamicArrayGet)
	*(.text._Z16renderPushMatrixv)
	*(.text._Z15renderPopMatrixv)
	*(.text._ZN12_GLOBAL__N_1L20dsiClusterVisibilityEPKmj .text._ZN12_GLOBAL__N_1L20dsiClusterVisibilityEPKmj.*)
	*(.text._ZN12_GLOBAL__N_116DsiGxBurstWriter4sendEPKmm)
	*(.text._ZN12_GLOBAL__N_116DsiGxBurstWriter3endEv)
	*(.text.dmaSetParams)
	*(.text._ZN12_GLOBAL__N_1L27dsiRecordCapturedMeshReplayEbi .text._ZN12_GLOBAL__N_1L27dsiRecordCapturedMeshReplayEbi.*)
	*(.text.dsiViewRadius)
	*(.text._ZN12_GLOBAL__N_1L26dsiDrawCompiledQuadsSimpleERK18RenderCapturedMesh .text._ZN12_GLOBAL__N_1L26dsiDrawCompiledQuadsSimpleERK18RenderCapturedMesh.*)
}
