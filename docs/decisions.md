# Decisions

Where the build differs from [PRD.md](../PRD.md), or settles something it left open.

| Topic | Decision | Why |
|---|---|---|
| Match limits | 0.50 or more is me. 0.33 or more is never a guest. A guest needs 5 clear checks averaging under 0.25 | OpenCV's demo uses 0.363. With test portraits, other photos of the same person averaged 0.7 and strangers reached 0.40. To be tuned on real clips |
| New faces while I am out of view | Need 10 clear checks averaging under 0.16 | It could be me coming back in dark glasses or a hat |
| Lookalikes | A guest who scores close to me stays pixelated. One of the test pairs averages 0.26, just over the limit | "When unsure, blur" wins over "guests are clear". The limit is to be tuned on real clips, not loosened to pass a test |
| Frozen or skipped video | After more than 0.2 s without a new analysed picture, every guest is unknown again | People can change places unseen. The OBS test exposed the locked face this way before the rule existed |
| Hard cuts | A guest whose face suddenly looks different is unknown again | Virtual cameras and capture cards can cut to another view, where people are in other places |
| Identification thread | Identification runs apart from detection. An answer is dropped if that face became doubtful meanwhile | On a busy laptop the two together took 200 ms, which left gaps in detection |
| Lock window | While it is open, every face is hidden | Face numbers and identities must not change under the user's click |
| Learning a face | Each direction accepts any clear look of the same person after 3.5 s | Someone who only turns slightly should still be able to lock |
| One lock for all filters | Every Blurry filter shares the locked face | Studio Mode puts a separate copy on air, and it must know who to hide |
| Hotkeys | Panic and Blur every face are global | OBS does not offer hotkeys on filters |
| Walking out | A face moving quickly and about to cross the edge counts as leaving | Detection often loses it just before the edge |
| Speed target (A4, A5) | Missed frames are under 1%. Added processor use was 11-17% and added draw time 0.1-2.7 ms, so the slowest runs go past the 15% and 2 ms limits | Checking faces less often would save time but could expose the locked person, so the limits are reported, not forced |
| Status after locking | The filter's status text refreshes 2 s after locking | It was written before the person had been recognised, and said they were out of the picture |
| Tests inside the OBS app | Run in a separate copy of OBS with a stand-in for the missing `rtmp-services` plugin | The installed OBS lacks that plugin and stops with an error before loading scenes |
| 160x120 cameras | Pictures under 240 wide are enlarged three times before analysis, and faces from 24 pixels wide can be told apart there (40 on other cameras) | The user streams at this size on purpose. Enlarging finds eyes and mouth more exactly |
| Sharpness limit on tiny cameras | Stays at 40, so soft guests stay pixelated | Below about 35, the locked person was wrongly cleared in up to 9 of 22 measured cases. At 50 or more, never |
| Slow or tiny cameras | Held back at least 200 ms | At ten pictures a second, 100 ms was too short to see the next picture, and a returning face showed for one frame |
| One dropped picture | The "nobody was watching" gap grows from 0.2 s to at most 0.25 s on slow cameras | At ten pictures a second a single lost picture already reached 0.2 s and hid every guest |
| Outline | An oval made of whole blocks, 10% larger than the Coverage setting. Every block the oval touches is drawn whole. When the cover joins two places it gets longer, with face-sized ends | The user asked for a face shape instead of the blocky square, with the pixels making the shape and no sharp edge cutting them. A plain oval around a moving face would leave the ends bare |
| Smallest safe Coverage | 150%, said in the slider's hint. The default stays 160% | Tests with the oval: none exposed at 160% and 150%, one frame at 140%, several scenes at 130%, most at 100% (140% and below were measured with a smooth edge) |
