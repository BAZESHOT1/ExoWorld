
## Stage 5.6 follow-up (user feedback): water and pond sounds 8x quieter

All water voices in Water/ExoWaterAudio.cpp (MakeVoiceDescs(): stream, lake waves, waterfall, underwater, ear-pressure, dive splash, frogs) and the ear-pressure layer base (EarPressureBaseVol) are multiplied by WaterMaster = 0.125f (-18.06 dB): stream 0.34 -> 0.0425, lake 0.25 -> 0.03125, waterfall 0.46 -> 0.0575, underwater 0.34 -> 0.0425, ear-pressure 0.40 -> 0.05, dive splash 0.60 -> 0.075, frogs 0.16 -> 0.02. Distance gain / LPF / envelope curves unchanged; ExoWaterAudio::SelfTests still pass (ExoSelfTest 566 checks, 0 failures).
