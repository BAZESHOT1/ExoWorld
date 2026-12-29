#include "Rendering/ExoQualitySubsystem.h"

#include "Core/ExoLog.h"
#include "Core/ExoWorldSettings.h"

#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/App.h"
#include "Misc/CommandLine.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "RenderTimer.h"
#include "UnrealClient.h"

namespace
{
	/** Master quality override: -1 = use UExoWorldSettings::Quality (URL/ini), 0..3 = Low/Medium/High/Ultra. */
	TAutoConsoleVariable<int32> CVarExoQuality(
		TEXT("Exo.Quality"),
		-1,
		TEXT("ExoWorld quality preset override: -1 = use UExoWorldSettings::Quality (URL ?Quality= / ini), ")
		TEXT("0 = Low, 1 = Medium, 2 = High, 3 = Ultra. Polled live; applied presets survive scalability groups."),
		ECVF_Default);

	TAutoConsoleVariable<int32> CVarExoPerfLog(
		TEXT("Exo.PerfLog"),
		0,
		TEXT("1 = log a rolling frame-time summary (avg / 1% low / max / spikes / GT-RT-RHI ms) every Exo.Perf.LogInterval seconds ")
		TEXT("and append rows to Saved/Profiling/ExoPerf.csv. Also enabled by -ExoPerfLog on the command line."),
		ECVF_Default);

	TAutoConsoleVariable<float> CVarExoPerfLogInterval(
		TEXT("Exo.Perf.LogInterval"),
		3.0f,
		TEXT("Seconds between ExoPerf summary lines while Exo.PerfLog 1 (1..30, default 3)."),
		ECVF_Default);

	struct FExoQualityCVarEntry
	{
		const TCHAR* Name;
		const TCHAR* Value;
	};

	struct FExoWaterSettings
	{
		int32 Quality = 2;
		int32 Mist = 1;
		int32 RenderRadius = 2;
	};

	/**
	 * Stage 3.1 preset tables. Every preset re-states the full state that can differ between presets so switching
	 * presets at runtime (console Exo.Quality) is deterministic.
	 *
	 * Clarity contract shared by ALL presets: 100 % screen percentage (manual, no dynamic resolution), TSR with
	 * native history (no 200 % history / resurrection), no film grain / chromatic aberration / lens flare / motion
	 * blur / DoF, frozen static sky-light capture, VSM non-Nanite coarse pages off.
	 */
	const FExoQualityCVarEntry GCommonCVars[] =
	{
		{ TEXT("r.ScreenPercentage"), TEXT("100") },
		{ TEXT("r.ScreenPercentage.Default"), TEXT("100") },
		{ TEXT("r.ScreenPercentage.Default.Desktop.Mode"), TEXT("2") },
		{ TEXT("r.DynamicRes.OperationMode"), TEXT("0") },
		{ TEXT("r.TSR.History.ScreenPercentage"), TEXT("100") },
		{ TEXT("r.TSR.Resurrection"), TEXT("0") },
		{ TEXT("r.SceneColorFringeQuality"), TEXT("0") },
		{ TEXT("r.LensFlareQuality"), TEXT("0") },
		{ TEXT("r.MotionBlurQuality"), TEXT("0") },
		{ TEXT("r.DepthOfFieldQuality"), TEXT("0") },
		// Stage 5.7: r.SkyLight.RealTimeReflectionCapture.FreezeAfterCycles moved to the per-preset tables (Low 2 /
		// Medium 2 / High 3 / Ultra 4, per STAGE_5_7_OPT_RENDER.md) so a re-arm stops capturing after fewer cycles.
		{ TEXT("r.Shadow.Virtual.NonNanite.IncludeInCoarsePages"), TEXT("0") },
		{ TEXT("r.Shadow.RadiusThreshold"), TEXT("0.02") },
		{ TEXT("r.Lumen.TranslucencyReflections.FrontLayer.EnableForProject"), TEXT("0") },
		{ TEXT("r.Lumen.TranslucencyReflections.FrontLayer.Enable"), TEXT("0") },
		{ TEXT("r.Lumen.HardwareRayTracing"), TEXT("0") },
		{ TEXT("r.RayTracing"), TEXT("0") },
	};

	// --- Low: Lumen GI OFF (sun + captured skylight + SSAO), TAA, VSM at half density, 50 % view-distance scale,
	//     no volumetric fog, lowest water quality, no clouds / no mountain fog, cheap capture + SSS + translucency
	//     lighting volume. For weak GPUs; shaded forest goes darker/flatter than Medium.
	//     Stage 5.7: every preset table restates the full state, so new Stage 5.7 knobs carry explicit values in all
	//     four tables (ExoGraphics::DefaultsForPreset() mirrors the overlapping keys - guarded by ExoSelfTest).
	const FExoQualityCVarEntry GCVarsLow[] =
	{
		{ TEXT("r.ViewDistanceScale"), TEXT("0.5") },
		{ TEXT("r.Streaming.PoolSize"), TEXT("2048") },
		{ TEXT("r.AntiAliasingMethod"), TEXT("2") },
		{ TEXT("r.Shadow.Virtual.Enable"), TEXT("1") },
		{ TEXT("r.Shadow.Virtual.MaxPhysicalPages"), TEXT("1024") },
		{ TEXT("r.Shadow.Virtual.ResolutionLodBiasDirectional"), TEXT("2.0") },
		{ TEXT("r.Shadow.Virtual.ResolutionLodBiasDirectionalMoving"), TEXT("2.0") },
		{ TEXT("r.Shadow.Virtual.CoarsePagePixelThresholdDynamic"), TEXT("64") },
		{ TEXT("r.Shadow.Virtual.SMRT.RayCountDirectional"), TEXT("2") },
		{ TEXT("r.Shadow.Virtual.SMRT.SamplesPerRayDirectional"), TEXT("1") },
		{ TEXT("r.Shadow.Virtual.ProjectionMethodDirectional"), TEXT("0") },
		{ TEXT("r.DynamicGlobalIlluminationMethod"), TEXT("0") },
		{ TEXT("r.Lumen.DiffuseIndirect.Allow"), TEXT("0") },
		{ TEXT("r.Lumen.FinalGatherMethod"), TEXT("0") },
		{ TEXT("r.Lumen.IrradianceFieldGather.NumProbesToTraceBudget"), TEXT("50") },
		{ TEXT("r.Lumen.IrradianceFieldGather.GridResolution"), TEXT("32") },
		{ TEXT("r.Lumen.Reflections.Allow"), TEXT("0") },
		{ TEXT("r.SSR.Quality"), TEXT("2") },
		{ TEXT("r.VolumetricFog"), TEXT("0") },
		{ TEXT("r.TranslucencyLightingVolume.Dim"), TEXT("32") },
		{ TEXT("r.SSS.Quality"), TEXT("0") },
		{ TEXT("r.SSS.SampleSet"), TEXT("0") },
		{ TEXT("r.SkyLight.RealTimeReflectionCapture.FreezeAfterCycles"), TEXT("2") },
		{ TEXT("r.BloomQuality"), TEXT("2") },
		{ TEXT("r.EyeAdaptationQuality"), TEXT("1") },
		{ TEXT("r.TSR.History.UpdateQuality"), TEXT("1") },
		{ TEXT("r.TSR.RejectionAntiAliasingQuality"), TEXT("1") },
		{ TEXT("r.TSR.ReprojectionField"), TEXT("0") },
		{ TEXT("r.TSR.ShadingRejection.Flickering"), TEXT("1") },
		{ TEXT("r.Nanite.MaxPixelsPerEdge"), TEXT("4.0") },
		{ TEXT("r.AmbientOcclusionLevels"), TEXT("1") },
		// Stage 5.7 sky/veg (same values as the auto tables in ExoSkyVisuals / ExoMountainFog / ExoVegPerf; explicit
		// here so the tables are the single canonical preset description).
		{ TEXT("Exo.Sky.Clouds"), TEXT("0") },
		{ TEXT("Exo.Sky.MountainFog"), TEXT("0") },
		{ TEXT("Exo.Sky.CaptureAngleDegrees"), TEXT("2.6") },
		{ TEXT("Exo.Sky.CaptureIntervalSeconds"), TEXT("3.6") },
		{ TEXT("Exo.Veg.ShrubShadows"), TEXT("0") },
		{ TEXT("Exo.Veg.WPO.CullCm"), TEXT("1700") },
		{ TEXT("Exo.Veg.WPO.Velocity"), TEXT("0") },
		{ TEXT("Exo.Tree.WPO.CullCm"), TEXT("6000") },
		{ TEXT("Exo.Tree.WPO.Velocity"), TEXT("0") },
		{ TEXT("Exo.Rock.Shadows"), TEXT("0") },
	};

	// --- Medium (DEFAULT, 100 FPS @ 1080p target on RTX 2070 SUPER): Lumen GI kept ON through the cheap
	//     Irradiance Field Gather path (FinalGatherMethod 0 — turning Lumen GI fully off makes shaded forest go dark
	//     and flat), Lumen reflections OFF (SSR fallback), TAA instead of TSR (-2.4 ms at 1080p), VSM at half
	//     resolution (LOD bias 2), Nanite 3 px/edge, 60 % view-distance scale, no volumetric fog, light water.
	//     Stage 5.7 additions (verified against UE 5.9 source, see Docs/STAGE_5_7_OPT_CONFIG.md):
	//       Lumen IFG budget 100 -> 70 probes/frame and GridResolution 64 -> 48 (engine defaults 100 / 64): fewer
	//       world-space radiance-cache probes traced/updated per frame; lighting converges over a few more frames,
	//       it does NOT darken (same probes, same interpolation).
	//       r.TranslucencyLightingVolume.Dim 64 -> 48 (engine default 64; 42 % fewer voxels in the cascaded
	//       volume injected/blurred every frame; only water, mist and translucent puffs sample it).
	//       r.SSS.SampleSet 2 -> 1 (27 -> 19 separable samples; the SSS pass measured 1.65 ms when the player
	//       character's Subsurface Profile skin is on screen).
	//       FreezeAfterCycles 2 (instead of 4): a sky-light re-arm captures ~32 frames instead of 4 s duty cycle.
	//       Clouds stay volumetric (Exo.Sky.Clouds 2) with the Medium cloud profile (shadow map + sky AO off,
	//       14 km tracing, view 0.45, 64-ray cap), mountain fog 10 puffs (auto), tree WPO cull 85 m, shrub WPO
	//       cull 26 m, shrubs / pebbles cast no shadows (Exo.Sky.Cloud* overrides and Exo.Sky.MountainFog.MaxPuffs
	//       stay at -1 auto so the cloud / fog profiles own them).
	const FExoQualityCVarEntry GCVarsMedium[] =
	{
		{ TEXT("r.ViewDistanceScale"), TEXT("0.6") },
		{ TEXT("r.Streaming.PoolSize"), TEXT("3072") },
		{ TEXT("r.AntiAliasingMethod"), TEXT("2") },
		{ TEXT("r.Shadow.Virtual.Enable"), TEXT("1") },
		{ TEXT("r.Shadow.Virtual.MaxPhysicalPages"), TEXT("2048") },
		{ TEXT("r.Shadow.Virtual.ResolutionLodBiasDirectional"), TEXT("2.0") },
		{ TEXT("r.Shadow.Virtual.ResolutionLodBiasDirectionalMoving"), TEXT("2.0") },
		{ TEXT("r.Shadow.Virtual.CoarsePagePixelThresholdDynamic"), TEXT("32") },
		{ TEXT("r.Shadow.Virtual.SMRT.RayCountDirectional"), TEXT("2") },
		{ TEXT("r.Shadow.Virtual.SMRT.SamplesPerRayDirectional"), TEXT("1") },
		{ TEXT("r.Shadow.Virtual.ProjectionMethodDirectional"), TEXT("0") },
		{ TEXT("r.DynamicGlobalIlluminationMethod"), TEXT("1") },
		{ TEXT("r.Lumen.DiffuseIndirect.Allow"), TEXT("1") },
		{ TEXT("r.Lumen.FinalGatherMethod"), TEXT("0") },
		{ TEXT("r.Lumen.IrradianceFieldGather.NumProbesToTraceBudget"), TEXT("70") },
		{ TEXT("r.Lumen.IrradianceFieldGather.GridResolution"), TEXT("48") },
		{ TEXT("r.Lumen.Reflections.Allow"), TEXT("0") },
		{ TEXT("r.SSR.Quality"), TEXT("2") },
		{ TEXT("r.Lumen.ScreenProbeGather.DownsampleFactor"), TEXT("64") },
		{ TEXT("r.Lumen.ScreenProbeGather.RadianceCache.ProbeResolution"), TEXT("8") },
		{ TEXT("r.Lumen.ScreenProbeGather.NumAdaptiveProbes"), TEXT("0") },
		{ TEXT("r.Lumen.ScreenProbeGather.RadianceCache.NumProbesToTraceBudget"), TEXT("50") },
		{ TEXT("r.Lumen.ScreenProbeGather.TracingOctahedronResolution"), TEXT("6") },
		{ TEXT("r.LumenScene.DirectLighting.UpdateFactor"), TEXT("64") },
		{ TEXT("r.LumenScene.Radiosity.UpdateFactor"), TEXT("128") },
		{ TEXT("r.LumenScene.SurfaceCache.CardMaxResolution"), TEXT("256") },
		{ TEXT("r.LumenScene.SurfaceCache.AtlasSize"), TEXT("2048") },
		{ TEXT("r.Lumen.Reflections.DownsampleFactor"), TEXT("2") },
		{ TEXT("r.Lumen.Reflections.MaxRoughnessToTraceForFoliage"), TEXT("0.0") },
		{ TEXT("r.VolumetricFog"), TEXT("0") },
		{ TEXT("r.TranslucencyLightingVolume.Dim"), TEXT("48") },
		{ TEXT("r.SSS.Quality"), TEXT("0") },
		{ TEXT("r.SSS.SampleSet"), TEXT("1") },
		{ TEXT("r.SkyLight.RealTimeReflectionCapture.FreezeAfterCycles"), TEXT("2") },
		{ TEXT("r.BloomQuality"), TEXT("3") },
		{ TEXT("r.EyeAdaptationQuality"), TEXT("1") },
		{ TEXT("r.TSR.History.UpdateQuality"), TEXT("2") },
		{ TEXT("r.TSR.RejectionAntiAliasingQuality"), TEXT("2") },
		{ TEXT("r.TSR.ReprojectionField"), TEXT("1") },
		{ TEXT("r.TSR.ShadingRejection.Flickering"), TEXT("1") },
		{ TEXT("r.Nanite.MaxPixelsPerEdge"), TEXT("3.0") },
		{ TEXT("r.AmbientOcclusionLevels"), TEXT("2") },
		{ TEXT("Exo.Sky.Clouds"), TEXT("2") },
		{ TEXT("Exo.Sky.MountainFog"), TEXT("1") },
		{ TEXT("Exo.Sky.CaptureAngleDegrees"), TEXT("2.2") },
		{ TEXT("Exo.Sky.CaptureIntervalSeconds"), TEXT("3.0") },
		{ TEXT("Exo.Veg.ShrubShadows"), TEXT("0") },
		{ TEXT("Exo.Veg.WPO.CullCm"), TEXT("2600") },
		{ TEXT("Exo.Veg.WPO.Velocity"), TEXT("0") },
		{ TEXT("Exo.Tree.WPO.CullCm"), TEXT("8500") },
		{ TEXT("Exo.Tree.WPO.Velocity"), TEXT("0") },
		{ TEXT("Exo.Rock.Shadows"), TEXT("0") },
	};

	// --- High: the Stage 2.5 / Stage 3 tuned Lumen + VSM look (RENDERING_QUALITY.md values): TSR, Lumen Screen
	//     Probe Gather GI + Lumen reflections, full-resolution VSM (bias 0), 16 px volumetric fog, water High.
	//     Stage 5.7: High keeps the full look; only the shared engine defaults (TLV dim 64, SSS samples 2) are
	//     restated so switching down to Medium and back up restores them, plus the High cloud profile (shadow map
	//     512 / sky AO 1024, 24 km tracing, view 0.65 - auto from ExoSkyVisuals), 16 fog puffs (auto), capture
	//     cadence 2.2 deg / 3.0 s, FreezeAfterCycles 3, veg WPO culls 34 m / 110 m, shrub shadows still off.
	const FExoQualityCVarEntry GCVarsHigh[] =
	{
		{ TEXT("r.ViewDistanceScale"), TEXT("1.0") },
		{ TEXT("r.Streaming.PoolSize"), TEXT("4096") },
		{ TEXT("r.AntiAliasingMethod"), TEXT("4") },
		{ TEXT("r.Shadow.Virtual.Enable"), TEXT("1") },
		{ TEXT("r.Shadow.Virtual.MaxPhysicalPages"), TEXT("4096") },
		{ TEXT("r.Shadow.Virtual.ResolutionLodBiasDirectional"), TEXT("0") },
		{ TEXT("r.Shadow.Virtual.ResolutionLodBiasDirectionalMoving"), TEXT("0") },
		{ TEXT("r.Shadow.Virtual.CoarsePagePixelThresholdDynamic"), TEXT("32") },
		{ TEXT("r.Shadow.Virtual.SMRT.RayCountDirectional"), TEXT("4") },
		{ TEXT("r.Shadow.Virtual.SMRT.SamplesPerRayDirectional"), TEXT("2") },
		{ TEXT("r.Shadow.Virtual.ProjectionMethodDirectional"), TEXT("0") },
		{ TEXT("r.DynamicGlobalIlluminationMethod"), TEXT("1") },
		{ TEXT("r.Lumen.DiffuseIndirect.Allow"), TEXT("1") },
		{ TEXT("r.Lumen.FinalGatherMethod"), TEXT("1") },
		{ TEXT("r.Lumen.IrradianceFieldGather.NumProbesToTraceBudget"), TEXT("400") },
		{ TEXT("r.Lumen.IrradianceFieldGather.GridResolution"), TEXT("64") },
		{ TEXT("r.Lumen.Reflections.Allow"), TEXT("1") },
		{ TEXT("r.SSR.Quality"), TEXT("3") },
		{ TEXT("r.Lumen.ScreenProbeGather.DownsampleFactor"), TEXT("32") },
		{ TEXT("r.Lumen.ScreenProbeGather.RadianceCache.ProbeResolution"), TEXT("16") },
		{ TEXT("r.Lumen.ScreenProbeGather.NumAdaptiveProbes"), TEXT("4") },
		{ TEXT("r.Lumen.ScreenProbeGather.RadianceCache.NumProbesToTraceBudget"), TEXT("100") },
		{ TEXT("r.Lumen.ScreenProbeGather.TracingOctahedronResolution"), TEXT("8") },
		{ TEXT("r.Lumen.Reflections.DownsampleFactor"), TEXT("2") },
		{ TEXT("r.Lumen.Reflections.MaxRoughnessToTraceForFoliage"), TEXT("0.1") },
		{ TEXT("r.LumenScene.SurfaceCache.AtlasSize"), TEXT("4096") },
		{ TEXT("r.LumenScene.SurfaceCache.CardMaxResolution"), TEXT("512") },
		{ TEXT("r.LumenScene.DirectLighting.UpdateFactor"), TEXT("32") },
		{ TEXT("r.LumenScene.Radiosity.UpdateFactor"), TEXT("64") },
		{ TEXT("r.VolumetricFog"), TEXT("1") },
		{ TEXT("r.VolumetricFog.GridPixelSize"), TEXT("16") },
		{ TEXT("r.VolumetricFog.GridSizeZ"), TEXT("64") },
		{ TEXT("r.VolumetricFog.HistoryMissSupersampleCount"), TEXT("2") },
		{ TEXT("r.TranslucencyLightingVolume.Dim"), TEXT("64") },
		{ TEXT("r.SSS.Quality"), TEXT("0") },
		{ TEXT("r.SSS.SampleSet"), TEXT("2") },
		{ TEXT("r.SkyLight.RealTimeReflectionCapture.FreezeAfterCycles"), TEXT("3") },
		{ TEXT("r.BloomQuality"), TEXT("4") },
		{ TEXT("r.EyeAdaptationQuality"), TEXT("2") },
		{ TEXT("r.TSR.History.UpdateQuality"), TEXT("3") },
		{ TEXT("r.TSR.RejectionAntiAliasingQuality"), TEXT("2") },
		{ TEXT("r.TSR.ReprojectionField"), TEXT("1") },
		{ TEXT("r.TSR.ShadingRejection.Flickering"), TEXT("1") },
		{ TEXT("r.Nanite.MaxPixelsPerEdge"), TEXT("1.0") },
		{ TEXT("r.AmbientOcclusionLevels"), TEXT("-1") },
		{ TEXT("Exo.Sky.Clouds"), TEXT("2") },
		{ TEXT("Exo.Sky.MountainFog"), TEXT("1") },
		{ TEXT("Exo.Sky.CaptureAngleDegrees"), TEXT("2.2") },
		{ TEXT("Exo.Sky.CaptureIntervalSeconds"), TEXT("3.0") },
		{ TEXT("Exo.Veg.ShrubShadows"), TEXT("0") },
		{ TEXT("Exo.Veg.WPO.CullCm"), TEXT("3400") },
		{ TEXT("Exo.Veg.WPO.Velocity"), TEXT("0") },
		{ TEXT("Exo.Tree.WPO.CullCm"), TEXT("11000") },
		{ TEXT("Exo.Tree.WPO.Velocity"), TEXT("0") },
		{ TEXT("Exo.Rock.Shadows"), TEXT("0") },
	};

	// --- Ultra: High with denser Lumen / sharper VSM / volumetric 8 px fog / full-res reflections.
	//     Stage 5.7: Ultra keeps the full cloud profile (2048 shadow map + 2048 sky AO, 45 km, view 1.0 - auto),
	//     20 fog puffs (auto), FreezeAfterCycles 4, capture cadence 2.0 deg / 2.6 s, SSS quality 1 / sample set 2,
	//     TLV dim 64, shrub shadows ON (Exo.Veg.ShrubShadows 1), WPO culls 42 m / 130 m, WPO velocity still off.
	const FExoQualityCVarEntry GCVarsUltra[] =
	{
		{ TEXT("r.ViewDistanceScale"), TEXT("1.0") },
		{ TEXT("r.Streaming.PoolSize"), TEXT("5120") },
		{ TEXT("r.AntiAliasingMethod"), TEXT("4") },
		{ TEXT("r.Shadow.Virtual.Enable"), TEXT("1") },
		{ TEXT("r.Shadow.Virtual.MaxPhysicalPages"), TEXT("4096") },
		{ TEXT("r.Shadow.Virtual.ResolutionLodBiasDirectional"), TEXT("-0.5") },
		{ TEXT("r.Shadow.Virtual.ResolutionLodBiasDirectionalMoving"), TEXT("-0.5") },
		{ TEXT("r.Shadow.Virtual.CoarsePagePixelThresholdDynamic"), TEXT("16") },
		{ TEXT("r.Shadow.Virtual.SMRT.RayCountDirectional"), TEXT("8") },
		{ TEXT("r.Shadow.Virtual.SMRT.SamplesPerRayDirectional"), TEXT("4") },
		{ TEXT("r.Shadow.Virtual.ProjectionMethodDirectional"), TEXT("0") },
		{ TEXT("r.DynamicGlobalIlluminationMethod"), TEXT("1") },
		{ TEXT("r.Lumen.DiffuseIndirect.Allow"), TEXT("1") },
		{ TEXT("r.Lumen.FinalGatherMethod"), TEXT("1") },
		{ TEXT("r.Lumen.IrradianceFieldGather.NumProbesToTraceBudget"), TEXT("400") },
		{ TEXT("r.Lumen.IrradianceFieldGather.GridResolution"), TEXT("64") },
		{ TEXT("r.Lumen.Reflections.Allow"), TEXT("1") },
		{ TEXT("r.SSR.Quality"), TEXT("3") },
		{ TEXT("r.Lumen.ScreenProbeGather.DownsampleFactor"), TEXT("16") },
		{ TEXT("r.Lumen.ScreenProbeGather.RadianceCache.ProbeResolution"), TEXT("32") },
		{ TEXT("r.Lumen.ScreenProbeGather.NumAdaptiveProbes"), TEXT("8") },
		{ TEXT("r.Lumen.ScreenProbeGather.RadianceCache.NumProbesToTraceBudget"), TEXT("150") },
		{ TEXT("r.Lumen.ScreenProbeGather.TracingOctahedronResolution"), TEXT("8") },
		{ TEXT("r.Lumen.Reflections.DownsampleFactor"), TEXT("1") },
		{ TEXT("r.Lumen.Reflections.MaxRoughnessToTraceForFoliage"), TEXT("0.4") },
		{ TEXT("r.LumenScene.SurfaceCache.AtlasSize"), TEXT("4096") },
		{ TEXT("r.LumenScene.SurfaceCache.CardMaxResolution"), TEXT("512") },
		{ TEXT("r.LumenScene.DirectLighting.UpdateFactor"), TEXT("32") },
		{ TEXT("r.LumenScene.Radiosity.UpdateFactor"), TEXT("64") },
		{ TEXT("r.VolumetricFog"), TEXT("1") },
		{ TEXT("r.VolumetricFog.GridPixelSize"), TEXT("8") },
		{ TEXT("r.VolumetricFog.GridSizeZ"), TEXT("128") },
		{ TEXT("r.VolumetricFog.HistoryMissSupersampleCount"), TEXT("4") },
		{ TEXT("r.TranslucencyLightingVolume.Dim"), TEXT("64") },
		{ TEXT("r.SSS.Quality"), TEXT("1") },
		{ TEXT("r.SSS.SampleSet"), TEXT("2") },
		{ TEXT("r.SkyLight.RealTimeReflectionCapture.FreezeAfterCycles"), TEXT("4") },
		{ TEXT("r.BloomQuality"), TEXT("5") },
		{ TEXT("r.EyeAdaptationQuality"), TEXT("2") },
		{ TEXT("r.TSR.History.UpdateQuality"), TEXT("3") },
		{ TEXT("r.TSR.RejectionAntiAliasingQuality"), TEXT("3") },
		{ TEXT("r.TSR.ReprojectionField"), TEXT("1") },
		{ TEXT("r.TSR.ShadingRejection.Flickering"), TEXT("1") },
		{ TEXT("r.Nanite.MaxPixelsPerEdge"), TEXT("1.0") },
		{ TEXT("r.AmbientOcclusionLevels"), TEXT("-1") },
		{ TEXT("Exo.Sky.Clouds"), TEXT("2") },
		{ TEXT("Exo.Sky.MountainFog"), TEXT("1") },
		{ TEXT("Exo.Sky.CaptureAngleDegrees"), TEXT("2.0") },
		{ TEXT("Exo.Sky.CaptureIntervalSeconds"), TEXT("2.6") },
		{ TEXT("Exo.Veg.ShrubShadows"), TEXT("1") },
		{ TEXT("Exo.Veg.WPO.CullCm"), TEXT("4200") },
		{ TEXT("Exo.Veg.WPO.Velocity"), TEXT("0") },
		{ TEXT("Exo.Tree.WPO.CullCm"), TEXT("13000") },
		{ TEXT("Exo.Tree.WPO.Velocity"), TEXT("0") },
		{ TEXT("Exo.Rock.Shadows"), TEXT("0") },
	};

	FExoWaterSettings WaterSettingsForPreset(EExoQualityPreset Preset)
	{
		switch (Preset)
		{
		case EExoQualityPreset::Low:    return { 0, 0, 1 };
		case EExoQualityPreset::Medium: return { 1, 1, 2 };
		case EExoQualityPreset::Ultra:  return { 3, 1, 2 };
		case EExoQualityPreset::High:
		default:                        return { 2, 1, 2 };
		}
	}

	const FExoQualityCVarEntry* TableForPreset(EExoQualityPreset Preset, int32& OutCount)
	{
		switch (Preset)
		{
		case EExoQualityPreset::Low:    OutCount = UE_ARRAY_COUNT(GCVarsLow);    return GCVarsLow;
		case EExoQualityPreset::Medium: OutCount = UE_ARRAY_COUNT(GCVarsMedium); return GCVarsMedium;
		case EExoQualityPreset::Ultra:  OutCount = UE_ARRAY_COUNT(GCVarsUltra);  return GCVarsUltra;
		case EExoQualityPreset::High:
		default:                        OutCount = UE_ARRAY_COUNT(GCVarsHigh);   return GCVarsHigh;
		}
	}

	int32 SetCVarByConsole(const TCHAR* Name, const TCHAR* Value, bool& bOutChanged)
	{
		bOutChanged = false;
		IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Name);
		if (!CVar)
		{
			return 0; // cvar not present in this engine build / configuration
		}
		const FString Current = CVar->GetString();
		if (Current.Equals(Value, ESearchCase::IgnoreCase))
		{
			return 1;
		}
		CVar->Set(Value, ECVF_SetByConsole);
		bOutChanged = true;
		return 1;
	}

	FString GetCVarString(const TCHAR* Name)
	{
		if (const IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Name))
		{
			return CVar->GetString();
		}
		return TEXT("<unset>");
	}

	/** Applies the renderer + water cvars (no UObject state). Returns the number of cvars whose value changed. */
	int32 ApplyRenderCVars(UWorld* World, EExoQualityPreset Preset)
	{
		int32 Changed = 0;
		int32 Applied = 0;

		auto ApplyTable = [&Changed, &Applied](const FExoQualityCVarEntry* Table, int32 Count)
		{
			for (int32 i = 0; i < Count; ++i)
			{
				bool bChanged = false;
				if (SetCVarByConsole(Table[i].Name, Table[i].Value, bChanged) != 0)
				{
					++Applied;
					Changed += bChanged ? 1 : 0;
				}
			}
		};

		int32 PresetCount = 0;
		const FExoQualityCVarEntry* PresetTable = TableForPreset(Preset, PresetCount);
		ApplyTable(PresetTable, PresetCount);
		ApplyTable(GCommonCVars, UE_ARRAY_COUNT(GCommonCVars));

		// Water renderer (Agent A9's Exo.Water.* cvars + ExoWaterQuality command; the renderer also polls its cvars).
		const FExoWaterSettings Water = WaterSettingsForPreset(Preset);
		bool bDummy = false;
		SetCVarByConsole(TEXT("Exo.Water.Mist"), *FString::FromInt(Water.Mist), bDummy);
		SetCVarByConsole(TEXT("Exo.Water.RenderRadius"), *FString::FromInt(Water.RenderRadius), bDummy);
		{
			// ExoWaterQuality <n>: sets Exo.Water.Quality and pushes it to the live renderer (if any), logging the change.
			FString WaterCmd = FString::Printf(TEXT("ExoWaterQuality %d"), Water.Quality);
			if (World && GEngine && World->IsGameWorld() && !World->IsNetMode(NM_DedicatedServer))
			{
				GEngine->Exec(World, *WaterCmd);
			}
			else
			{
				SetCVarByConsole(TEXT("Exo.Water.Quality"), *FString::FromInt(Water.Quality), bDummy);
			}
		}
		return Changed;
	}

	void HandleExoQualityCommand(const TArray<FString>& Args, UWorld* World)
	{
		UWorld* TargetWorld = World;
		if (!TargetWorld && GEngine)
		{
			for (const FWorldContext& Ctx : GEngine->GetWorldContexts())
			{
				if (Ctx.World() && Ctx.World()->IsGameWorld())
				{
					TargetWorld = Ctx.World();
					break;
				}
			}
		}
		UExoQualitySubsystem* Sub = TargetWorld ? TargetWorld->GetSubsystem<UExoQualitySubsystem>() : nullptr;
		if (Args.Num() == 0)
		{
			if (Sub)
			{
				UE_LOG(LogExoRender, Log, TEXT("ExoQuality: current preset %s (%d), Exo.Quality=%d."),
					UExoQualitySubsystem::PresetName(Sub->GetPreset()), static_cast<int32>(Sub->GetPreset()),
					CVarExoQuality.GetValueOnGameThread());
			}
			else
			{
				UE_LOG(LogExoRender, Log, TEXT("ExoQuality: no ExoQuality subsystem in the current world (Exo.Quality=%d)."), CVarExoQuality.GetValueOnGameThread());
			}
			return;
		}
		EExoQualityPreset NewPreset = EExoQualityPreset::Medium;
		if (!UExoQualitySubsystem::ParsePreset(Args[0], NewPreset))
		{
			UE_LOG(LogExoRender, Warning, TEXT("ExoQuality: unrecognized preset '%s' (use 0..3 or low/medium/high/ultra)."), *Args[0]);
			return;
		}
		CVarExoQuality.AsVariable()->Set(static_cast<int32>(NewPreset), ECVF_SetByConsole);
		if (Sub)
		{
			Sub->ApplyPreset(NewPreset, TEXT("ExoQuality command"), true);
		}
		else
		{
			if (UExoWorldSettings* Settings = GetMutableDefault<UExoWorldSettings>())
			{
				Settings->Quality = NewPreset;
			}
			ApplyRenderCVars(TargetWorld, NewPreset);
			UE_LOG(LogExoRender, Log, TEXT("ExoQuality: applied %s (%d) without a subsystem instance (cvars + UExoWorldSettings::Quality only)."),
				UExoQualitySubsystem::PresetName(NewPreset), static_cast<int32>(NewPreset));
		}
	}

	void HandleExoQualityReportCommand(const TArray<FString>& Args, UWorld* World)
	{
		UWorld* TargetWorld = World;
		if (!TargetWorld && GEngine)
		{
			for (const FWorldContext& Ctx : GEngine->GetWorldContexts())
			{
				if (Ctx.World() && Ctx.World()->IsGameWorld())
				{
					TargetWorld = Ctx.World();
					break;
				}
			}
		}
		if (UExoQualitySubsystem* Sub = TargetWorld ? TargetWorld->GetSubsystem<UExoQualitySubsystem>() : nullptr)
		{
			Sub->LogQualityReportNow(TEXT("ExoQuality.Report"));
		}
		else
		{
			UE_LOG(LogExoRender, Log, TEXT("ExoQuality.Report: no subsystem in world; Exo.Quality=%d r.ViewDistanceScale=%s LumenGI=%s LumenRefl=%s VSM=%s"),
				CVarExoQuality.GetValueOnGameThread(),
				*GetCVarString(TEXT("r.ViewDistanceScale")),
				*GetCVarString(TEXT("r.Lumen.DiffuseIndirect.Allow")),
				*GetCVarString(TEXT("r.Lumen.Reflections.Allow")),
				*GetCVarString(TEXT("r.Shadow.Virtual.Enable")));
		}
	}

	void HandleExoPerfLogCommand(const TArray<FString>& Args, UWorld* World)
	{
		int32 Value = 1;
		if (Args.Num() > 0)
		{
			Value = FCString::Atoi(*Args[0]) != 0 ? 1 : 0;
		}
		else
		{
			Value = CVarExoPerfLog.GetValueOnGameThread() != 0 ? 0 : 1;
		}
		CVarExoPerfLog.AsVariable()->Set(Value, ECVF_SetByConsole);
		UE_LOG(LogExoRender, Log, TEXT("ExoPerfLog: %s (interval %.1f s)."), Value ? TEXT("ON") : TEXT("OFF"), CVarExoPerfLogInterval.GetValueOnGameThread());
	}

	FAutoConsoleCommandWithWorldAndArgs GExoQualityCmd(
		TEXT("ExoQuality"),
		TEXT("ExoQuality [0..3|low|medium|high|ultra]: apply a quality preset now (also sets Exo.Quality)."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&HandleExoQualityCommand));

	FAutoConsoleCommandWithWorldAndArgs GExoQualityReportCmd(
		TEXT("ExoQuality.Report"),
		TEXT("Log the active quality preset and the effective values of the key renderer cvars."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&HandleExoQualityReportCommand));

	FAutoConsoleCommandWithWorldAndArgs GExoPerfLogCmd(
		TEXT("ExoPerfLog"),
		TEXT("ExoPerfLog [0|1]: toggle the rolling frame-time summary log (same as Exo.PerfLog)."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&HandleExoPerfLogCommand));
}

// ============================================================================
// Lifecycle
// ============================================================================

bool UExoQualitySubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

UExoQualitySubsystem* UExoQualitySubsystem::Get(const UObject* WorldContextObject)
{
	UWorld* World = WorldContextObject ? WorldContextObject->GetWorld() : nullptr;
	return World ? World->GetSubsystem<UExoQualitySubsystem>() : nullptr;
}

void UExoQualitySubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
}

void UExoQualitySubsystem::OnWorldBeginPlay(UWorld& InWorld)
{
	Super::OnWorldBeginPlay(InWorld);

	UWorld* World = &InWorld;
	if (World->IsNetMode(NM_DedicatedServer))
	{
		// Dedicated servers render nothing; keep only the CDO preset (server-side streaming / density).
		bWorldReady = false;
		return;
	}

	bWorldReady = true;
	SessionSeconds = 0.0;
	WindowStartSessionSeconds = 0.0;

	const EExoQualityPreset Initial = ResolveInitialPreset();
	ApplyPreset(Initial, TEXT("world-begin"));

	if (FParse::Param(FCommandLine::Get(), TEXT("ExoPerfLog")) || FParse::Param(FCommandLine::Get(), TEXT("Exo.PerfLog")))
	{
		CVarExoPerfLog.AsVariable()->Set(1, ECVF_SetByConsole);
	}
	if (CVarExoPerfLog.GetValueOnGameThread() != 0)
	{
		UE_LOG(LogExoRender, Log, TEXT("ExoPerf: frame-time logging ON (interval %.1f s, csv '%s')."), CVarExoPerfLogInterval.GetValueOnGameThread(), *PerfCsvPath);
	}
}

void UExoQualitySubsystem::Deinitialize()
{
	bWorldReady = false;
	WindowFrameMs.Reset();
	Super::Deinitialize();
}

TStatId UExoQualitySubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UExoQualitySubsystem, STATGROUP_Tickables);
}

bool UExoQualitySubsystem::IsTickable() const
{
	return !IsTemplate() && bWorldReady;
}

// ============================================================================
// Presets
// ============================================================================

const TCHAR* UExoQualitySubsystem::PresetName(EExoQualityPreset Preset)
{
	switch (Preset)
	{
	case EExoQualityPreset::Low:    return TEXT("Low");
	case EExoQualityPreset::Medium: return TEXT("Medium");
	case EExoQualityPreset::Ultra:  return TEXT("Ultra");
	case EExoQualityPreset::High:
	default:                        return TEXT("High");
	}
}

bool UExoQualitySubsystem::ParsePreset(const FString& Text, EExoQualityPreset& OutPreset)
{
	const FString T = Text.TrimStartAndEnd().ToLower();
	if (T == TEXT("0") || T == TEXT("low"))        { OutPreset = EExoQualityPreset::Low; return true; }
	if (T == TEXT("1") || T == TEXT("medium") || T == TEXT("med")) { OutPreset = EExoQualityPreset::Medium; return true; }
	if (T == TEXT("2") || T == TEXT("high"))       { OutPreset = EExoQualityPreset::High; return true; }
	if (T == TEXT("3") || T == TEXT("ultra") || T == TEXT("epic")) { OutPreset = EExoQualityPreset::Ultra; return true; }
	return false;
}

int32 UExoQualitySubsystem::WaterQualityForPreset(EExoQualityPreset Preset)
{
	return WaterSettingsForPreset(Preset).Quality;
}

int32 UExoQualitySubsystem::WaterMistForPreset(EExoQualityPreset Preset)
{
	return WaterSettingsForPreset(Preset).Mist;
}

bool UExoQualitySubsystem::GetPresetCVarValue(EExoQualityPreset Preset, const TCHAR* CVarName, FString& OutValue)
{
	if (!CVarName)
	{
		return false;
	}
	// ApplyRenderCVars() applies the preset table first and GCommonCVars last, so the common table wins.
	int32 Count = 0;
	const FExoQualityCVarEntry* Table = TableForPreset(Preset, Count);
	if (Table)
	{
		for (int32 i = 0; i < Count; ++i)
		{
			if (FCString::Stricmp(Table[i].Name, CVarName) == 0)
			{
				OutValue = Table[i].Value;
				return true;
			}
		}
	}
	for (const FExoQualityCVarEntry& Entry : GCommonCVars)
	{
		if (FCString::Stricmp(Entry.Name, CVarName) == 0)
		{
			OutValue = Entry.Value;
			return true;
		}
	}
	return false;
}

EExoQualityPreset UExoQualitySubsystem::ResolveInitialPreset() const
{
	const int32 CVarValue = CVarExoQuality.GetValueOnGameThread();
	if (CVarValue >= 0 && CVarValue <= 3)
	{
		return static_cast<EExoQualityPreset>(CVarValue);
	}
	if (const UExoWorldSettings* Settings = UExoWorldSettings::Get())
	{
		return Settings->Quality;
	}
	return EExoQualityPreset::Medium;
}

void UExoQualitySubsystem::ApplyPreset(EExoQualityPreset Preset, const TCHAR* Source, bool bExplicitPresetChange)
{
	UWorld* World = GetWorld();
	const bool bDedicated = World && World->IsNetMode(NM_DedicatedServer);

	// UExoWorldSettings::Quality (CDO) drives chunk streaming radius (ExoChunkSubsystem::EffectiveViewRadius) and
	// vegetation density / LOD distances (ExoVegetationSubsystem). Mutating the CDO before InitializeWorld (GameMode
	// InitGame) is what makes ?Quality=Medium really thin the world; at runtime the renderer/water parts apply
	// immediately and the streaming radius follows on the next streaming evaluation.
	if (UExoWorldSettings* Settings = GetMutableDefault<UExoWorldSettings>())
	{
		Settings->Quality = Preset;
	}

	int32 Changed = 0;
	if (!bDedicated)
	{
		Changed = ApplyRenderCVars(World, Preset);
	}

	CurrentPreset = Preset;
	LastSeenQualityCVar = CVarExoQuality.GetValueOnGameThread();
	bApplied = true;
	// Stage 5.7: UExoUISubsystem::Tick polls this serial and re-seeds the stored per-key graphics keys from
	// ExoGraphics::DefaultsForPreset() when the preset changed or the apply was an explicit preset command.
	++PresetApplySerial;
	bLastPresetApplyExplicit = bExplicitPresetChange;

	UE_LOG(LogExoRender, Log, TEXT("ExoQuality: applied preset %s (%d) from '%s' | explicit=%d serial=%u | cvars changed=%d | Exo.Quality=%d viewDistanceScale=%s VSM=%s lodBias=%s LumenGI=%s LumenRefl=%s IFGbudget=%s IFGgrid=%s TLVdim=%s SSSset=%s freeze=%s volFog=%s bloomQ=%s TSRupdate=%s NaniteMPE=%s waterQ=%d mist=%d radius=%d."),
		PresetName(Preset), static_cast<int32>(Preset), Source ? Source : TEXT("?"), bExplicitPresetChange ? 1 : 0, PresetApplySerial, Changed,
		CVarExoQuality.GetValueOnGameThread(),
		*GetCVarString(TEXT("r.ViewDistanceScale")),
		*GetCVarString(TEXT("r.Shadow.Virtual.Enable")),
		*GetCVarString(TEXT("r.Shadow.Virtual.ResolutionLodBiasDirectional")),
		*GetCVarString(TEXT("r.Lumen.DiffuseIndirect.Allow")),
		*GetCVarString(TEXT("r.Lumen.Reflections.Allow")),
		*GetCVarString(TEXT("r.Lumen.IrradianceFieldGather.NumProbesToTraceBudget")),
		*GetCVarString(TEXT("r.Lumen.IrradianceFieldGather.GridResolution")),
		*GetCVarString(TEXT("r.TranslucencyLightingVolume.Dim")),
		*GetCVarString(TEXT("r.SSS.SampleSet")),
		*GetCVarString(TEXT("r.SkyLight.RealTimeReflectionCapture.FreezeAfterCycles")),
		*GetCVarString(TEXT("r.VolumetricFog")),
		*GetCVarString(TEXT("r.BloomQuality")),
		*GetCVarString(TEXT("r.TSR.History.UpdateQuality")),
		*GetCVarString(TEXT("r.Nanite.MaxPixelsPerEdge")),
		WaterSettingsForPreset(Preset).Quality, WaterSettingsForPreset(Preset).Mist, WaterSettingsForPreset(Preset).RenderRadius);
}

void UExoQualitySubsystem::PollQualityCVar()
{
	const int32 Value = CVarExoQuality.GetValueOnGameThread();
	if (Value < 0 || Value > 3)
	{
		LastSeenQualityCVar = Value;
		return;
	}
	if (Value != static_cast<int32>(CurrentPreset) || Value != LastSeenQualityCVar || !bApplied)
	{
		ApplyPreset(static_cast<EExoQualityPreset>(Value), TEXT("Exo.Quality"), true);
	}
}

void UExoQualitySubsystem::LogQualityReportNow(const TCHAR* Reason) const
{
	int32 ViewX = 0, ViewY = 0;
	if (GEngine && GEngine->GameViewport && GEngine->GameViewport->Viewport)
	{
		const FIntPoint Size = GEngine->GameViewport->Viewport->GetSizeXY();
		ViewX = Size.X;
		ViewY = Size.Y;
	}
	const UExoWorldSettings* Settings = UExoWorldSettings::Get();
	UE_LOG(LogExoRender, Log, TEXT("ExoQuality.Report[%s]: preset=%s(%d) Exo.Quality=%d settings.Quality=%d | viewport %dx%d | screenPct=%s AA=%s TSRhist=%s TSRupdate=%s sharpenCvar=%s"),
		Reason ? Reason : TEXT("?"), PresetName(CurrentPreset), static_cast<int32>(CurrentPreset), CVarExoQuality.GetValueOnGameThread(),
		Settings ? static_cast<int32>(Settings->Quality) : -1, ViewX, ViewY,
		*GetCVarString(TEXT("r.ScreenPercentage")), *GetCVarString(TEXT("r.AntiAliasingMethod")),
		*GetCVarString(TEXT("r.TSR.History.ScreenPercentage")), *GetCVarString(TEXT("r.TSR.History.UpdateQuality")),
		*GetCVarString(TEXT("r.Tonemapper.Sharpen")));
	UE_LOG(LogExoRender, Log, TEXT("ExoQuality.Report[%s]: viewDistanceScale=%s pool=%s | VSM=%s pages=%s bias=%s/%s SMRT=%sx%s proj=%s nonNaniteCoarse=%s | LumenGI=%s LumenRefl=%s SPG=%s radProbe=%s adapt=%s budget=%s reflDS=%s | volFog=%s grid=%s/%s bloomQ=%s EyeAdaptQ=%s NaniteMPE=%s AOlevels=%s"),
		Reason ? Reason : TEXT("?"),
		*GetCVarString(TEXT("r.ViewDistanceScale")), *GetCVarString(TEXT("r.Streaming.PoolSize")),
		*GetCVarString(TEXT("r.Shadow.Virtual.Enable")), *GetCVarString(TEXT("r.Shadow.Virtual.MaxPhysicalPages")),
		*GetCVarString(TEXT("r.Shadow.Virtual.ResolutionLodBiasDirectional")), *GetCVarString(TEXT("r.Shadow.Virtual.ResolutionLodBiasDirectionalMoving")),
		*GetCVarString(TEXT("r.Shadow.Virtual.SMRT.RayCountDirectional")), *GetCVarString(TEXT("r.Shadow.Virtual.SMRT.SamplesPerRayDirectional")),
		*GetCVarString(TEXT("r.Shadow.Virtual.ProjectionMethodDirectional")), *GetCVarString(TEXT("r.Shadow.Virtual.NonNanite.IncludeInCoarsePages")),
		*GetCVarString(TEXT("r.Lumen.DiffuseIndirect.Allow")), *GetCVarString(TEXT("r.Lumen.Reflections.Allow")),
		*GetCVarString(TEXT("r.Lumen.ScreenProbeGather.DownsampleFactor")), *GetCVarString(TEXT("r.Lumen.ScreenProbeGather.RadianceCache.ProbeResolution")),
		*GetCVarString(TEXT("r.Lumen.ScreenProbeGather.NumAdaptiveProbes")), *GetCVarString(TEXT("r.Lumen.ScreenProbeGather.RadianceCache.NumProbesToTraceBudget")),
		*GetCVarString(TEXT("r.Lumen.Reflections.DownsampleFactor")),
		*GetCVarString(TEXT("r.VolumetricFog")), *GetCVarString(TEXT("r.VolumetricFog.GridPixelSize")), *GetCVarString(TEXT("r.VolumetricFog.GridSizeZ")),
		*GetCVarString(TEXT("r.BloomQuality")), *GetCVarString(TEXT("r.EyeAdaptationQuality")), *GetCVarString(TEXT("r.Nanite.MaxPixelsPerEdge")),
		*GetCVarString(TEXT("r.AmbientOcclusionLevels")));
	UE_LOG(LogExoRender, Log, TEXT("ExoQuality.Report[%s]: waterQ=%s mist=%s radius=%s | perfLog=%d interval=%.1f tool=%s"),
		Reason ? Reason : TEXT("?"),
		*GetCVarString(TEXT("Exo.Water.Quality")), *GetCVarString(TEXT("Exo.Water.Mist")), *GetCVarString(TEXT("Exo.Water.RenderRadius")),
		CVarExoPerfLog.GetValueOnGameThread(), CVarExoPerfLogInterval.GetValueOnGameThread(), TEXT("ExoQuality / ExoQuality.Report / ExoPerfLog"));
}

// ============================================================================
// Tick: live preset polling + frame-time logger
// ============================================================================

void UExoQualitySubsystem::Tick(float DeltaTime)
{
	Super::Tick(DeltaTime);

	if (!bWorldReady)
	{
		return;
	}
	UWorld* World = GetWorld();
	if (!World || World->IsNetMode(NM_DedicatedServer))
	{
		return;
	}

	PollQualityCVar();

	if (CVarExoPerfLog.GetValueOnGameThread() == 0)
	{
		if (WindowFrameMs.Num() > 0 || WindowSeconds > 0.0)
		{
			WindowFrameMs.Reset();
			WindowSeconds = 0.0;
			ThreadAccumGameMs = ThreadAccumRenderMs = ThreadAccumRhiMs = 0.0;
			ThreadSamples = 0;
		}
		return;
	}

	if (World->IsPaused())
	{
		WindowStartSessionSeconds = SessionSeconds;
		return;
	}

	const float FrameMs = static_cast<float>(FApp::GetDeltaTime() * 1000.0);
	if (!(FrameMs > 0.0f) || FrameMs > 5000.0f)
	{
		return;
	}
	if (WindowFrameMs.Num() == 0)
	{
		WindowStartSessionSeconds = SessionSeconds;
	}

	WindowFrameMs.Add(FrameMs);
	WindowSeconds += FrameMs * 0.001;
	SessionSeconds += FrameMs * 0.001;

	// Thread timings of the last drawn frame (cycles -> ms).
	ThreadAccumGameMs += FPlatformTime::ToMilliseconds(GGameThreadTime);
	ThreadAccumRenderMs += FPlatformTime::ToMilliseconds(GRenderThreadTime);
	ThreadAccumRhiMs += FPlatformTime::ToMilliseconds(GRHIThreadTime);
	++ThreadSamples;

	const float Interval = FMath::Clamp(CVarExoPerfLogInterval.GetValueOnGameThread(), 1.0f, 30.0f);
	if (WindowSeconds >= Interval)
	{
		FlushPerfWindow();
	}
}

void UExoQualitySubsystem::ResetPerfWindow()
{
	WindowFrameMs.Reset();
	WindowSeconds = 0.0;
	ThreadAccumGameMs = ThreadAccumRenderMs = ThreadAccumRhiMs = 0.0;
	ThreadSamples = 0;
	WindowStartSessionSeconds = SessionSeconds;
}

void UExoQualitySubsystem::OpenPerfCsvIfNeeded()
{
	if (bPerfCsvHeaderTried)
	{
		return;
	}
	bPerfCsvHeaderTried = true;
	PerfCsvPath = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Profiling"), TEXT("ExoPerf.csv"));
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(PerfCsvPath), true);
	bCsvHasHeader = FPaths::FileExists(PerfCsvPath);
	if (!bCsvHasHeader)
	{
		const FString Header = TEXT("utc,world_s,preset,exo_quality_cvar,frames,avg_ms,avg_fps,low1_fps,p95_ms,p99_ms,p99_9_ms,max_ms,max_at_s,spikes_16_7,spikes_25,spikes_33,gt_ms,rt_ms,rhi_ms,view_w,view_h,view_distance_scale\n");
		bCsvHasHeader = FFileHelper::SaveStringToFile(Header, *PerfCsvPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM, &IFileManager::Get(), FILEWRITE_Append);
	}
}

void UExoQualitySubsystem::FlushPerfWindow()
{
	const int32 Num = WindowFrameMs.Num();
	if (Num <= 0)
	{
		WindowSeconds = 0.0;
		return;
	}

	TArray<float> Sorted = WindowFrameMs;
	Sorted.Sort();

	double SumMs = 0.0;
	int32 Spikes16 = 0, Spikes25 = 0, Spikes33 = 0;
	float MaxMs = 0.0f;
	for (const float Ms : WindowFrameMs)
	{
		SumMs += Ms;
		MaxMs = FMath::Max(MaxMs, Ms);
		Spikes16 += (Ms > 16.7f) ? 1 : 0;
		Spikes25 += (Ms > 25.0f) ? 1 : 0;
		Spikes33 += (Ms > 33.3f) ? 1 : 0;
	}
	const float AvgMs = static_cast<float>(SumMs / Num);
	const float AvgFps = (SumMs > 0.0) ? static_cast<float>(Num * 1000.0 / SumMs) : 0.0f;
	const float P95 = Sorted[FMath::Clamp(FMath::FloorToInt(0.95f * (Num - 1)), 0, Num - 1)];
	const float P99 = Sorted[FMath::Clamp(FMath::FloorToInt(0.99f * (Num - 1)), 0, Num - 1)];
	const float P999 = Sorted[FMath::Clamp(FMath::FloorToInt(0.999f * (Num - 1)), 0, Num - 1)];
	const float Low1Fps = (P99 > 0.0f) ? 1000.0f / P99 : 0.0f;
	const double MaxAtS = SessionSeconds; // end of window: max happened somewhere in [WindowStart, SessionSeconds]

	const double GtMs = ThreadSamples > 0 ? ThreadAccumGameMs / ThreadSamples : 0.0;
	const double RtMs = ThreadSamples > 0 ? ThreadAccumRenderMs / ThreadSamples : 0.0;
	const double RhiMs = ThreadSamples > 0 ? ThreadAccumRhiMs / ThreadSamples : 0.0;

	int32 ViewX = 0, ViewY = 0;
	if (GEngine && GEngine->GameViewport && GEngine->GameViewport->Viewport)
	{
		const FIntPoint Size = GEngine->GameViewport->Viewport->GetSizeXY();
		ViewX = Size.X;
		ViewY = Size.Y;
	}

	UE_LOG(LogExoRender, Log,
		TEXT("ExoPerf: t=%.1fs [%s] frames=%d avg=%.2f ms (%.1f fps) 1%%low=%.1f fps (p99 %.2f ms) p95=%.2f p99.9=%.2f max=%.2f ms | spikes>16.7=%d >25=%d >33=%d | GT=%.2f RT=%.2f RHIT=%.2f ms | %dx%d viewScale=%s"),
		SessionSeconds, PresetName(CurrentPreset), Num, AvgMs, AvgFps, Low1Fps, P99, P95, P999, MaxMs,
		Spikes16, Spikes25, Spikes33, GtMs, RtMs, RhiMs, ViewX, ViewY, *GetCVarString(TEXT("r.ViewDistanceScale")));

	OpenPerfCsvIfNeeded();
	const FString Row = FString::Printf(
		TEXT("%s,%.2f,%s,%d,%d,%.3f,%.2f,%.2f,%.3f,%.3f,%.3f,%.3f,%.2f,%d,%d,%d,%.2f,%.2f,%.2f,%d,%d,%s\n"),
		*FDateTime::UtcNow().ToIso8601(), SessionSeconds, PresetName(CurrentPreset), CVarExoQuality.GetValueOnGameThread(), Num,
		AvgMs, AvgFps, Low1Fps, P95, P99, P999, MaxMs, MaxAtS, Spikes16, Spikes25, Spikes33, GtMs, RtMs, RhiMs, ViewX, ViewY,
		*GetCVarString(TEXT("r.ViewDistanceScale")));
	FFileHelper::SaveStringToFile(Row, *PerfCsvPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM, &IFileManager::Get(), FILEWRITE_Append);

	TotalLoggedFrames += Num;
	ResetPerfWindow();
}
