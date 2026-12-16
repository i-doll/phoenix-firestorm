/**
 * @file fsexperimentalindicators.cpp
 * @brief Cost and visual impact marks beside the settings of Preferences > Experimental
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Phoenix Firestorm Viewer Source Code
 * Copyright (C) 2026, The Phoenix Firestorm Project, Inc.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation;
 * version 2.1 of the License only.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 *
 * The Phoenix Firestorm Project, Inc., 1831 Oakwood Drive, Fairmont, Minnesota 56031-3225 USA
 * http://www.firestormviewer.org
 * $/LicenseInfo$
 */

#include "llviewerprecompiledheaders.h"

#include "fsexperimentalindicators.h"

#include "llcontrol.h"
#include "llfontgl.h"
#include "llpanel.h"
#include "llrender.h"
#include "llrender2dutils.h"
#include "lluicolortable.h"
#include "lluictrl.h"
#include "llview.h"

#include <list>
#include <unordered_map>

namespace
{
    // Frame time an option costs when on. For tuning values, what raising them costs. Saves:
    // the option is there to make frames faster.
    enum class Cost : U8 { Saves, Low, Moderate, High, Count };

    // How much the option improves the picture. Little also covers options that trade a little
    // quality for speed, and everything that isn't about the picture at all.
    enum class VisualImpact : U8 { Large, Moderate, Little, Count };

    constexpr Cost CS = Cost::Saves;
    constexpr Cost CL = Cost::Low;
    constexpr Cost CM = Cost::Moderate;
    constexpr Cost CH = Cost::High;
    constexpr VisualImpact VL = VisualImpact::Large;
    constexpr VisualImpact VM = VisualImpact::Moderate;
    constexpr VisualImpact VN = VisualImpact::Little;

    struct Rating
    {
        const char* mSetting;
        Cost mCost;
        VisualImpact mVisual;
    };

    // Rough GPU costs measured on an RTX 5060 Ti at about 1920x1000 set the scale: high is a
    // millisecond or more (screen space reflections about 2.4 ms, sun shadow filtering about
    // 1 ms), moderate a few tenths (projector light cones 0.85 ms, GTAO 0.5 ms, skin scattering
    // 0.27 ms, dust motes 0.25 ms), low less than that (sun rays 0.15 ms, bloom, lens effects).
    // Settings with a control on the tabs but no entry here get no mark.
    const Rating RATINGS[] =
    {
        // General
        { "FollowCamFollowSubjectRotation", CL, VN },
        { "FSReportCameraAtAvatar", CL, VN },
        { "FSMouseLookPassonFix", CL, VN },
        { "FSMouselookAltToggle", CL, VN },
        { "FSGameControlAnalogMovement", CL, VN },
        { "FSGameControlHoldToAct", CL, VN },
        { "FSGameControlHoldSeconds", CL, VN },
        { "FSRenderNeighborAdjacentOnly", CS, VN },
        { "FSExperimentalReleaseNonAdjacentRegions", CS, VN },
        { "FSFetchOfflineIMsWhileOnline", CL, VN },
        { "FSBuildClientUndo", CL, VN },
        { "FSChatHistoryLinesShown", CS, VN },
        { "FSOfflineIMFetchIntervalSeconds", CL, VN },
        { "FSAvatarPositionRefreshIntervalSeconds", CL, VN },
        { "FSDebugDcThreshold", CL, VN },
        { "FSExperimentalPopoutChat", CL, VN },
        { "FSExperimentalPopoutInventory", CL, VN },
        { "FSExperimentalPopoutMap", CL, VN },
        { "FSExperimentalPopoutNearby", CL, VN },
        { "FSExperimentalPopoutAreaSearch", CL, VN },
        { "FSExperimentalPopoutPreferences", CL, VN },
        { "FSExperimentalPopoutSettings", CL, VN },
        { "FSExperimentalPopoutNotifications", CL, VN },
        { "FSHideUIFully", CL, VN },
        { "FSNameTagPillStyle", CL, VM },
        { "FSNameTagProfilePictures", CL, VM },
        { "FSNameTagPictureOnlyDistance", CL, VM },
        { "FSNameTagChatRangeRing", CL, VN },
        { "FSNameTagScaleWithDistance", CL, VM },
        { "FSNameTagDistanceMinScale", CL, VM },
        { "FSNameTagIgnoreAlpha", CL, VM },
        { "RLVaExperimentalLoginPrivacy", CL, VN },
        { "FSRLVaProfileCommands", CL, VN },
        { "ExternalWebsocketSyncEnable", CL, VN },
        { "ExternalWebsocketSyncLocal", CL, VN },
        { "ExternalWebsocketForwardDebug", CL, VN },
        { "ExternalWebsocketSyncPort", CL, VN },
        { "FSMassObjectEditInventoryWorkers", CL, VN },
        { "FSGameControlSlowBelow", CL, VN },
        { "FSGameControlRunAt", CL, VN },
        { "FSGameControlSlowUsesStop", CL, VN },
        { "FSGameControlHoldActions", CL, VN },
        { "FSRegionUpdateBudgetMs", CM, VN },
        { "FSPerfRegionTeardownBudgetMs", CS, VN },
        { "FSStatusBarShowFrameTimes", CL, VN },
        { "FSPerfPrefetchPreferences", CS, VN },
        { "ChatServiceEnabled", CL, VN },
        { "FSGroupChatCloseGracePeriod", CL, VN },
        { "FSOmnifilterChangeColor", CL, VN },
        { "FSAsyncChatLogWrites", CS, VN },
        { "FSInventoryPositionHistory", CL, VN },
        { "FSPasteNoCopyAsLink", CL, VN },
        { "FSPerfInventoryDeferViews", CS, VN },
        { "FSBuildUndoDepth", CL, VN },
        { "FSBuildVerifiedLinkNumbers", CL, VN },
        { "FSContentsWholeLinkset", CL, VN },
        { "FSScriptDebugTimestamps", CL, VN },
        { "FSScriptProfilerAutoRefresh", CL, VN },
        { "FSScriptProfilerInterval", CL, VN },
        { "FSMediaInWorldFrameRate", CM, VN },
        { "FSMediaLowPriorityFrameRate", CL, VN },
        { "FSMediaHalfSizeLowPriority", CS, VN },
        { "FSMediaLowPriorityUpdateRate", CL, VN },
        { "FSMediaLowPriorityUpdatesPerFrame", CL, VN },
        { "FSMediaUnloadHiddenDelay", CS, VN },
        { "FSMediaBrowserExtraSwitches", CL, VN },

        // Photo
        { "RenderResolutionMultiplier", CH, VL },
        { "FSSnapshotWaitForTextures", CL, VM },
        { "FSSnapshotTextureWaitTimeout", CL, VM },
        { "RenderScreenSpaceReflections", CH, VL },
        { "RenderScreenSpaceReflectionIterations", CM, VM },
        { "RenderScreenSpaceReflectionsResolutionMultiplier", CM, VM },
        { "RenderScreenSpaceReflectionMaxThickness", CL, VM },
        { "RenderScreenSpaceReflectionMaxRoughness", CM, VM },
        { "RenderScreenSpaceReflectionMaxDepth", CM, VL },
        { "RenderScreenSpaceReflectionsFilterScale", CL, VL },
        { "FSRenderSSRPrecise", CL, VM },
        { "FSRenderDualFilterBlur", CS, VN },
        { "FSSnapshotAvatarsOnlyAnimesh", CL, VN },
        { "FSSnapshotAvatarsOnlySitObjects", CL, VN },
        { "FSSnapshotAvatarsOnlyParticles", CL, VN },
        { "FSSnapshotAvatarsOnlySelectedObjects", CL, VN },
        { "FSCutoutThickness", CL, VN },
        { "FSCutoutMarginPercent", CL, VN },
        { "FSCutoutSimplifyPx", CL, VN },
        { "FSCutoutCutHoles", CL, VN },
        { "FSCutoutMinHolePercent", CL, VN },
        { "FSCutoutPaperColor", CL, VN },
        { "FSCutoutEdgeTileM", CL, VN },
        { "FSCutoutEdgeMaterial", CL, VN },
        { "FSCutoutPaperNormal", CL, VN },
        { "FSCutoutPaperORM", CL, VN },

        // Effects: sun rays and dust
        { "FSRenderSunRays", CL, VL },
        { "FSRenderSunRaysStrength", CL, VM },
        { "FSRenderSunRaysDensity", CL, VM },
        { "FSRenderSunRaysAnisotropy", CL, VM },
        { "FSRenderSunRaysDistance", CL, VM },
        { "FSRenderSunRaysSteps", CM, VM },
        { "FSRenderSunRaysResolution", CM, VM },
        { "FSRenderSunRaysHeightFalloff", CL, VM },
        { "FSRenderSunRaysSkyColor", CL, VM },
        { "FSRenderSunRaysTint", CL, VM },
        { "FSRenderSunRaysSkyHaze", CL, VM },
        { "FSRenderSunRaysMoon", CL, VM },
        { "FSRenderDustMotes", CM, VM },
        { "FSRenderDustMotesDensity", CM, VM },
        { "FSRenderDustMotesSize", CL, VM },
        { "FSRenderDustMotesBrightness", CL, VM },
        { "FSRenderDustMotesRange", CM, VM },
        { "FSRenderDustMotesTurbulence", CL, VM },

        // Effects: bloom, colour grading, lens
        { "FSRenderBloom", CL, VL },
        { "FSRenderBloomStrength", CL, VM },
        { "FSRenderBloomThreshold", CL, VM },
        { "FSRenderBloomKnee", CL, VM },
        { "FSRenderBloomLevels", CL, VM },
        { "FSRenderBloomHQFilter", CL, VN },
        { "FSColorGrade", CL, VL },
        { "FSColorGradeTemperature", CL, VM },
        { "FSColorGradeTint", CL, VM },
        { "FSColorGradeLift", CL, VM },
        { "FSColorGradeGamma", CL, VM },
        { "FSColorGradeGain", CL, VM },
        { "FSColorGradeContrast", CL, VM },
        { "FSColorGradeSaturation", CL, VM },
        { "FSColorGradeVibrance", CL, VM },
        { "FSColorGradeShadowTint", CL, VM },
        { "FSColorGradeHighlightTint", CL, VM },
        { "FSColorGradeSplitBalance", CL, VM },
        { "FSColorGradeLUT", CL, VL },
        { "FSColorGradeLUTStrength", CL, VM },
        { "FSRenderChromaticAberration", CL, VM },
        { "FSRenderChromaticAberrationDoFOnly", CL, VM },
        { "FSRenderLensFlare", CL, VM },
        { "FSRenderLensFlareHQ", CL, VM },
        { "FSRenderLensFlareLights", CL, VM },
        { "FSRenderLensFlareStarburst", CL, VM },
        { "FSRenderLensFlareBlades", CL, VM },
        { "FSRenderFilmGrain", CL, VM },
        { "FSRenderFilmGrainSize", CL, VM },

        // Effects: projector light cones
        { "FSRenderSpotVolumetric", CM, VL },
        { "FSRenderSpotVolumetricStrength", CL, VM },
        { "FSRenderSpotVolumetricDensity", CL, VM },
        { "FSRenderSpotVolumetricMaxLights", CM, VM },
        { "FSRenderSpotVolumetricResolution", CM, VM },
        { "FSRenderSpotVolumetricSteps", CH, VN },
        { "FSRenderSpotVolumetricUnshadowed", CM, VM },
        { "FSRenderSpotVolumetricTemporal", CS, VN },
        { "FSRenderSpotVolumetricNearRange", CL, VM },
        { "FSRenderSpotVolumetricAnisotropy", CL, VM },
        { "FSRenderSpotVolumetricUseHeightFog", CL, VM },
        { "FSRenderPointLightScatter", CL, VL },
        { "FSRenderPointLightScatterStrength", CL, VM },
        { "FSRenderPointLightScatterDensity", CL, VM },
        { "FSRenderPointLightScatterMaxLights", CL, VM },
        { "FSRenderPointLightScatterClassic", CL, VM },
        { "FSRenderPointLightScatterAnisotropy", CL, VM },
        { "FSRenderPointLightScatterVariation", CL, VN },
        { "FSRenderPointLightScatterCoreSoftness", CL, VM },

        // Effects: water
        { "FSRenderWaterCaustics", CL, VM },
        { "FSRenderLightCaustics", CM, VM },
        { "FSRenderImpostorDepth", CL, VM },
        { "FSRenderSceneImpostors", CS, VM },
        { "FSRenderSceneImpostorDistance", CS, VM },
        { "FSRenderSceneImpostorAngle", CL, VN },
        { "FSRenderSceneImpostorUpdates", CL, VN },
        { "FSRenderWaterCausticsStrength", CL, VM },
        { "FSRenderWaterCausticsScale", CL, VM },
        { "FSRenderWaterCausticsSpeed", CL, VM },
        { "FSRenderWaterFoam", CL, VM },
        { "FSRenderWaterFoamWidth", CL, VM },
        { "FSRenderWaterFoamStrength", CL, VM },
        { "FSRenderWaterFoamDetail", CL, VM },
        { "FSRenderWaterRipples", CL, VL },
        { "FSRenderWaterRipplesStrength", CL, VM },
        { "FSRenderWaterRipplesSpeed", CL, VM },
        { "FSRenderWaterRipplesDamping", CL, VM },
        { "FSRenderWaterRipplesSplash", CL, VM },
        { "FSRenderWaterRipplesMaxSources", CL, VN },
        { "FSRenderWaterRipplesGridSize", CL, VM },
        { "FSRenderWaterRipplesResolution", CL, VN },
        { "FSRenderWaterRippleFoam", CL, VM },
        { "FSRenderWaterRippleFoamStrength", CL, VM },
        { "FSRenderWaterWindStrength", CL, VM },
        { "FSRenderWaterRippleObstacles", CL, VM },
        { "FSRenderWaterRippleObstacleWake", CL, VL },
        { "FSRenderWaterRippleWaterline", CL, VL },
        { "FSRenderWaterRippleWaterlineStrength", CL, VL },
        { "FSRenderSunGlints", CL, VM },
        { "FSRenderSunGlintsIntensity", CL, VM },
        { "FSRenderSunGlintsDensity", CL, VM },
        { "FSRenderWetShore", CL, VM },
        { "FSRenderWetShoreStrength", CL, VM },
        { "FSRenderWetShoreHeight", CL, VM },
        { "FSRenderWetShoreSwell", CL, VM },
        { "FSRenderShoreSwells", CL, VL },
        { "FSRenderShoreSwellsStrength", CL, VM },
        { "FSRenderShoreSwellsWavelength", CL, VM },
        { "FSRenderShoreSwellsSpeed", CL, VM },
        { "FSRenderShoreSwellsReach", CL, VM },
        { "FSRenderShoreSwellsTranslucency", CL, VM },
        { "FSRenderWaterPPR", CL, VM },
        { "FSRenderWaterFogVariation", CL, VM },
        { "FSRenderWaterFogPatchSize", CL, VM },

        // Effects: lens dirt, exposure and tone mapping, output
        { "FSRenderBloomLensDirt", CL, VM },
        { "FSRenderBloomLensDirtStrength", CL, VM },
        { "FSRenderExposureSpeedToBright", CL, VM },
        { "FSRenderExposureSpeedToDark", CL, VM },
        { "FSRenderExposureCenterWeight", CL, VM },
        { "FSRenderExposureRangeLimit", CL, VM },
        { "FSRenderExposureLogMetering", CL, VM },
        { "FSRenderDeband", CL, VM },
        { "FSRenderDebandStrength", CL, VM },
        { "FSRenderCASAfterAA", CL, VN },
        { "FSRenderVignetteInTonemap", CS, VN },

        // Effects: height fog
        { "FSRenderHeightFog", CL, VL },
        { "FSRenderHeightFogSkyColor", CL, VM },
        { "FSRenderHeightFogBaseAbsolute", CL, VM },
        { "FSRenderHeightFogSkyHaze", CL, VM },
        { "FSRenderHeightFogDensity", CL, VM },
        { "FSRenderHeightFogFalloff", CL, VM },
        { "FSRenderHeightFogBaseHeight", CL, VM },
        { "FSRenderHeightFogMaxOpacity", CL, VM },
        { "FSRenderHeightFogAnisotropy", CL, VM },
        { "FSRenderHeightFogTint", CL, VM },
        { "FSRenderHeightFogInteriors", CL, VM },
        { "FSRenderHeightFogInteriorRange", CL, VM },
        { "FSRenderHeightFogInteriorStrength", CL, VM },
        { "FSRenderVolumetricFog", CM, VL },
        { "FSRenderVolumetricFogResolution", CM, VN },
        { "FSRenderVolumetricFogSlices", CM, VN },
        { "FSRenderVolumetricFogRange", CL, VM },
        { "FSRenderVolumetricFogShadows", CL, VL },
        { "FSRenderVolumetricFogSkyAmbient", CL, VN },
        { "FSRenderVolumetricFogLocalLights", CL, VM },
        { "FSRenderVolumetricFogLocalLightStrength", CL, VM },

        // Effects: wind
        { "FSRenderWindEffects", CL, VM },
        { "FSRenderWindEffectsStrength", CL, VM },

        // Effects: weather. The weather as a whole costs a few tenths of a millisecond while it shows (the drops,
        // the haze, the ground layer); most of its options add little to that.
        { "FSWeatherEnabled", CM, VL },
        { "FSWeatherPrecipitation", CL, VL },
        { "FSWeatherAmount", CM, VL },
        { "FSWeatherFog", CL, VL },
        { "FSWeatherThunder", CL, VM },
        { "FSWeatherThunderStrikes", CL, VN },
        { "FSWeatherThunderShake", CL, VN },
        { "FSWeatherWindMin", CL, VM },
        { "FSWeatherWindMax", CL, VM },
        { "FSWeatherWindFollowRegion", CL, VN },
        { "FSWeatherWindFrom", CL, VN },
        { "FSWeatherSound", CL, VN },
        { "FSWeatherQuality", CM, VM },
        { "FSWeatherFlakeSize", CL, VM },
        { "FSWeatherSnowDensity", CM, VM },
        { "FSWeatherKeepReady", CL, VN },
        { "FSWeatherWetGround", CL, VL },
        { "FSWeatherPuddles", CL, VL },
        { "FSWeatherPuddleTrails", CL, VM },
        { "FSWeatherPuddleIce", CL, VL }, // ice on puddles: ideas from i-doll's weather work (https://github.com/i-doll/phoenix-firestorm, feat/weather)
        { "FSWeatherRainRings", CL, VM },
        { "FSWeatherSplashes", CL, VM },
        { "FSWeatherLyingSnow", CM, VL },
        { "FSWeatherSnowTrails", CL, VM },
        { "FSWeatherSnowTrailRange", CL, VM },
        { "FSWeatherSnowLightMelt", CL, VL },
        { "FSWeatherDeepSnow", CM, VL },
        { "FSWeatherDeepSnowRange", CL, VN },
        { "FSPerfDeepSnowNodeRate", CS, VN },
        { "FSWeatherDeepSnowCarve", CL, VM }, // carved prints: ideas from i-doll's weather work (https://github.com/i-doll/phoenix-firestorm, feat/weather)
        { "FSWeatherGroundReach", CM, VM },
        { "FSWeatherOnAvatars", CL, VM },
        { "FSWeatherBreath", CL, VN },
        { "FSWeatherRainbow", CL, VM },
        { "FSWeatherMistAfterRain", CL, VN },
        { "FSWeatherStormWind", CL, VM },
        { "FSWeatherLensDrops", CL, VM },
        // tint, fall speed, flutter, northern lights and debris: ideas from i-doll's weather work (https://github.com/i-doll/phoenix-firestorm, feat/weather)
        { "FSWeatherTint", CL, VM },
        { "FSWeatherTintStrength", CL, VM },
        { "FSWeatherFallSpeed", CL, VM },
        { "FSWeatherFlutter", CL, VL },
        { "FSWeatherNorthernLights", CL, VM },
        { "FSWeatherNorthernLightsStrength", CL, VL },
        { "FSWeatherDebris", CL, VM },
        { "FSWeatherDebrisAmount", CL, VL },

        // Effects: underwater light
        { "FSRenderUnderwaterRays", CM, VM },
        { "FSRenderUnderwaterRaysStrength", CL, VM },
        { "FSRenderUnderwaterRaysDensity", CL, VM },
        { "FSRenderUnderwaterRaysClarity", CL, VM },
        { "FSRenderUnderwaterRaysShafts", CL, VM },
        { "FSRenderUnderwaterRaysSteps", CM, VM },
        { "FSRenderUnderwaterRaysDistance", CL, VM },

        // Effects: sky and small touches
        { "FSRenderLensFlareMoon", CL, VM },
        { "FSRenderMoonCorona", CL, VM },
        { "FSRenderMoonGlade", CL, VM },
        { "FSRenderNightVision", CL, VM },
        { "FSRenderCloudSilverLining", CL, VM },
        { "FSRenderSunDiscDetail", CL, VM },
        { "FSRenderStarExtinction", CL, VM },
        { "FSRenderTwilightBands", CL, VM },
        { "FSRenderSnellsWindow", CL, VM },
        { "FSRenderSeaHorizon", CL, VM },
        { "FSRenderHalation", CL, VM },
        { "FSRenderAnamorphicStreaks", CL, VM },
        { "FSRenderFoliage", CL, VM },
        { "FSRenderFoliageStrength", CL, VM },
        { "FSRenderSoftParticles", CL, VM },
        { "FSRenderSoftParticlesDistance", CL, VN },
        { "FSRenderBicubicUpsample", CL, VN },
        { "FSRenderAerialPerspectiveLUTResolution", CL, VN },
        { "FSRenderAerialPerspectiveLUTSlices", CL, VN },

        // Rendering
        { "FSRenderSpecularAA", CL, VM },
        { "FSRenderSpecularAAStrength", CL, VM },
        { "FSRenderSpecularAAThreshold", CL, VM },
        { "FSRenderSunDiscSpecular", CL, VM },
        { "FSRenderAlphaCoverage", CL, VM },
        { "FSRenderAlphaCoverageStrength", CL, VM },
        { "FSRenderTerrainAntiTiling", CM, VM },
        { "FSRenderTerrainAntiTilingStrength", CL, VM },
        { "FSRenderTerrainAntiTilingHexDistance", CL, VN },
        { "FSRenderTerrainAntiTilingNoRotation", CL, VN },
        { "FSRenderFadeIn", CL, VM },
        { "FSRenderFadeInTime", CL, VM },
        { "FSRenderFadeLOD", CL, VM },
        { "FSRenderEffectiveDrawDistance", CS, VN },
        { "FSRenderEffectiveDrawDistanceScale", CS, VN },
        { "FSMeshLODRebuild", CL, VL },
        { "FSMeshLODRebuildMinRatio", CL, VM },
        { "FSMeshLODRebuildCacheMB", CL, VN },
        { "FSMeshLODRebuildDebug", CL, VN },
        { "FSRenderClusteredLights", CS, VN },
        { "FSRenderLocalLightShadows", CM, VL },
        { "FSRenderLocalLightShadowResolution", CL, VM },
        { "FSRenderLocalLightShadowDistance", CL, VN },
        { "FSRenderLocalLightShadowStrength", CL, VM },
        { "FSRenderLocalLightShadowFacesPerFrame", CM, VN },
        { "FSRenderAvatarOcclusion", CL, VM },
        { "FSRenderAvatarOcclusionStrength", CL, VM },
        { "FSRenderAvatarOcclusionShadow", CL, VM },
        { "FSRenderAvatarOcclusionMaxAvatars", CL, VL },
        { "FSRenderAvatarOcclusionDistance", CL, VL },
        { "FSRenderClusteredLightsDebug", CL, VN },
        { "FSRenderGTAO", CM, VL },
        { "FSRenderGTAORadius", CL, VM },
        { "FSRenderGTAOIntensity", CL, VM },
        { "FSRenderGTAOSlices", CM, VM },
        { "FSRenderGTAOHalfRes", CS, VN },
        { "FSRenderGTAOFromSSGI", CS, VN },
        { "FSRenderCreaseAO", CM, VM },
        { "FSRenderCreaseAORadius", CL, VM },
        { "FSRenderCreaseAOStrength", CL, VM },
        { "FSRenderAOFullRange", CL, VL },
        { "FSRenderBentNormals", CL, VM },
        { "FSRenderSSGI", CH, VL },
        { "FSRenderSSGIStrength", CL, VM },
        { "FSRenderSSGIRadius", CM, VM },
        { "FSRenderVisibilityBitmask", CL, VM },
        { "FSRenderVisibilityBitmaskThickness", CL, VM },
        { "FSRenderSSGIDisocclusionSlices", CL, VM },
        { "FSRenderDynamicResolution", CS, VN },
        { "FSRenderDynamicResolutionTargetFPS", CS, VN },
        { "FSRenderDynamicResolutionMinScale", CS, VN },
        { "FSRenderDynamicResolutionSharpness", CL, VM },
        { "FSRenderDynamicResolutionInterval", CL, VN },
        { "FSRenderFrameBudget", CS, VN },
        { "FSRenderFrameBudgetProbeRefresh", CS, VN },
        { "FSRenderFrameBudgetFarCascades", CS, VN },
        { "FSRenderFrameBudgetProjectorShadows", CS, VN },
        { "FSRenderFrameBudgetPointShadows", CS, VN },
        { "FSRenderFrameBudgetSpotVolumetrics", CS, VN },
        { "FSRenderFrameBudgetUnderwaterRays", CS, VN },
        { "FSRenderFrameBudgetSunRays", CS, VN },
        { "FSRenderFrameBudgetGlow", CS, VN },
        { "FSRenderFrameBudgetMirrors", CS, VN },
        { "FSRenderFrameBudgetSSRIterations", CS, VN },
        { "FSRenderFrameBudgetVRS", CS, VN },
        { "FSRenderUpscaler", CL, VM },
        { "FSRenderVRS", CS, VN },
        { "FSRenderVRSQuality", CL, VM },
        { "FSRenderVRSPeriphery", CS, VN },
        { "FSRenderMotionVectors", CL, VN },
        { "FSRenderMotionVectorsObjects", CL, VN },
        { "FSRenderMotionVectorsDebug", CL, VN },
        { "FSRenderFSR", CM, VM },
        { "FSRenderFSRRatio", CS, VM },
        { "FSRenderFSRFrameGen", CM, VM },
        { "FSRenderFSRReactive", CL, VM },
        { "FSPerfProbeUpdatePriority", CS, VN },
        { "FSPerfProbeSkipUnchanged", CS, VN },
        { "FSPerfProbeMaxStaleSeconds", CS, VN },
        { "FSPerfProbeSunAngleThreshold", CS, VN },
        { "FSPerfProbeRealtimeFacesPerFrame", CM, VM },
        { "FSRenderProbeFilterQuality", CM, VM },
        { "FSRenderProbeBlendSmooth", CL, VM },
        { "FSRenderProbeRefreshBlend", CL, VM },
        { "FSRenderProbeRefreshBlendTime", CL, VN },
        { "FSPerfProbeFastLights", CS, VN },
        { "FSPerfProbeReuseIrradiance", CS, VN },
        { "FSPerfProbeIrradianceMaxAge", CL, VN },
        { "FSPerfProbeSlowSky", CS, VN },
        { "FSPerfProbeSkyUnchangedPeriod", CS, VN },
        { "FSPerfProbeRelight", CS, VN },
        { "FSPerfProbeRelightBudgetMB", CS, VN },
        { "FSRenderSpecularOcclusion", CL, VM },
        { "FSRenderMicroShadows", CL, VM },
        { "FSRenderSpecularOcclusionStrength", CL, VM },
        { "FSRenderMicroShadowsStrength", CL, VM },
        { "FSRenderMultiscatterDiffuse", CL, VM },
        { "FSRenderMultiscatterDiffuseStrength", CL, VM },
        { "FSRenderConeSpecularOcclusion", CL, VM },
        { "FSRenderConeSpecularOcclusionStrength", CL, VM },
        { "FSRenderNormalMapAO", CM, VM },
        { "FSRenderNormalMapAOStrength", CL, VM },
        { "FSRenderSmoothTerminator", CL, VM },
        { "FSRenderSmoothTerminatorStrength", CL, VM },
        { "FSRenderSmoothTerminatorLength", CL, VM },
        { "FSRenderDiffuseAA", CL, VM },
        { "FSRenderDiffuseAAStrength", CL, VM },
        { "FSRenderEONDiffuse", CL, VM },
        { "FSRenderEONDiffuseStrength", CL, VM },
        { "FSRenderProbeSHBoost", CL, VM },
        { "FSRenderProbeSHBoostStrength", CL, VM },
        { "FSRenderProbeSHAdaptiveDering", CL, VN },
        { "FSRenderProbeParallaxRoughness", CL, VN },
        { "FSRenderHorizonCone", CL, VM },
        { "FSRenderHorizonConeStrength", CL, VM },
        { "FSRenderProbeInteriorMask", CM, VM },
        { "FSRenderProbeInteriorMaskStrength", CL, VM },
        { "FSRenderMultiscatter", CL, VM },
        { "RenderAlphaBlendShadows", CM, VM },
        { "RLVaDebugSphereUseOpaqueDepth", CL, VN },
        { "RenderAMDDisableShaderCache", CL, VN },
        { "RenderAMDDisableTextureThreading", CM, VN },
        { "RenderGLMultiThreadedTexturesNVIDIA", CS, VN },
        { "RenderRiggedDirectNormals", CL, VN },
        { "RenderRiggedLocalOrigin", CL, VN },
        { "RenderRiggedPreciseMath", CL, VN },
        { "FSRenderReverseZ", CL, VM },
        { "FSRenderTAA", CM, VL },
        { "FSRenderTAAHistory", CL, VM },
        { "FSRenderTAAReactive", CL, VN },
        { "FSRenderTAASharpness", CL, VN },
        { "FSRenderTAATextureBias", CL, VM },
        { "FSRenderPhysicalLights", CL, VM },
        { "FSRenderLightCausticsStrength", CL, VM },
        { "FSRenderLightCausticsDistance", CL, VN },
        { "FSRenderLightCausticsRoughness", CL, VN },
        { "FSRenderLightCausticsSteps", CM, VN },
        { "FSRenderBentNormalStrength", CL, VM },
        { "FSRenderSSRThicknessFraction", CL, VN },
        { "RenderScreenSpaceReflectionMaxStretch", CL, VN },
        { "FSRenderTemporalFilter", CL, VM },
        { "FSRenderTemporalFilterSSR", CL, VN },
        { "FSRenderTemporalFilterCaustics", CL, VN },
        { "FSRenderTemporalFilterContactShadows", CL, VN },
        { "FSRenderProbeSHDering", CL, VN },
        { "FSRenderProbeAvatars", CM, VM },
        { "FSRenderProbeNewFacesPerFrame", CM, VN },
        { "FSRenderProbeOcclusionKeepDistance", CL, VN },
        { "FSPerfProbeRelightMinHitRate", CS, VN },
        { "FSPerfProbeRelightReach", CL, VN },
        { "FSRenderAlphaHybridOITDistance", CM, VM },
        { "FSRenderAlphaHash", CL, VN },
        { "FSRenderCheapAlphaDistance", CS, VN },
        { "FSRenderTAAStillWeight", CL, VN },
        { "FSRenderVRSLighting", CS, VN },
        { "FSRenderVRSRiggedAlpha", CS, VN },
        { "FSRenderMotionVectorsMinPixels", CS, VN },
        { "FSRenderMotionVectorsDebugScale", CL, VN },
        { "FSRenderFSRSharpness", CL, VM },
        { "FSRenderFSRDebug", CL, VN },
        { "FSRenderFSRFrameGenAdaptive", CS, VN },
        { "FSRenderFSRFrameGenHalveLimit", CL, VN },
        { "FSRenderFSRFrameGenNativeFraction", CL, VN },
        { "FSRenderFSRReactiveScale", CL, VN },
        { "FSRenderFSRShadingChangeScale", CL, VN },
        { "FSRenderFSRAccumulationPerFrame", CL, VN },
        { "FSRenderFSRVelocityFactor", CL, VN },
        { "FSObjectRetentionFollowsFreeMemory", CL, VN },
        { "SceneLoadLowMemoryBound", CL, VN },
        { "SceneLoadHighMemoryBound", CL, VN },

        // Shadows
        { "RenderShadowCullMode", CS, VN },
        { "RenderShadowMinCasterTexels", CS, VN },
        { "FSRenderShadowMaxDistance", CM, VM },
        { "RenderShadowSplits", CM, VM },
        { "FSRenderShadowSplitsFullRange", CL, VM },
        { "FSRenderShadowFitDepth", CL, VM },
        { "FSRenderShadowFarCascadeInterval", CS, VN },
        { "FSRenderShadowFarCascadeResolution", CS, VN },
        { "FSRenderShadowFarCascadeMinCasterScale", CS, VN },
        { "FSRenderShadowAlphaCascades", CM, VM },
        { "FSRenderShadowReduceWhileMoving", CS, VN },
        { "FSImpostorUpdateBudget", CM, VN },
        { "FSImpostorMinInterval", CS, VN },
        { "FSRenderAvatarShadowDistance", CS, VN },
        { "FSRenderAvatarShadowCascades", CS, VN },
        { "FSRenderSpotShadowUpdateInterval", CS, VN },
        { "FSRenderShadowFastFilter", CS, VN },
        { "FSRenderShadowTexelSnap", CL, VM },
        { "FSRenderShadowSquareMaps", CS, VN },
        { "FSPerfSunShadowSkipBackFaces", CS, VN },
        { "FSRenderAlphaWBOIT", CM, VM },
        { "FSRenderAlphaVBOIT", CM, VM },
        { "FSRenderAlphaVBOITAdaptive", CL, VM },
        { "FSRenderAlphaVBOITSlices", CL, VN },
        { "FSRenderAlphaVBOITResolution", CM, VN },
        { "FSRenderAlphaVBOITBias", CL, VN },
        { "FSPerfAlphaVBOITCheapHidden", CS, VN },
        { "FSRenderAlphaVBOITGPUDriven", CL, VN },
        { "FSRenderAlphaGlassScattering", CM, VL },
        { "FSRenderAlphaGlassRefraction", CL, VM },
        { "FSRenderAlphaGlassDiffusion", CL, VM },
        { "RenderShadowPCSS", CH, VL },
        { "RenderShadowPCSSLightSize", CL, VM },
        { "FSRenderShadowScreenFilter", CL, VM },
        { "FSRenderShadowScreenFilterTemporal", CL, VL },
        { "FSRenderShadowSlopeBias", CL, VL },
        { "FSRenderShadowSlopeBiasConstant", CL, VL },
        { "FSRenderShadowBiasMetric", CL, VM },
        { "FSRenderShadowBiasMetres", CL, VM },
        { "FSRenderShadowBiasTexels", CL, VN },
        { "FSPerfShadowMergedBatches", CS, VN },
        { "FSPerfShadowStaticCache", CS, VN },
        { "FSPerfShadowStaticCacheSunAngle", CS, VN },
        { "FSPerfShadowStaticCacheStable", CS, VN },
        { "FSPerfShadowStaticCacheGLTF", CS, VN },
        { "FSPerfShadowStaticCacheFilter", CS, VN },
        { "FSPerfShadowStaticCacheDemote", CS, VN },
        { "FSPerfShadowSinglePass", CS, VN },
        { "FSPerfSpotShadowCache", CS, VN },
        { "FSPerfSpotShadowSplit", CS, VN },
        { "FSPerfProjectorShadowAvatarCull", CS, VN },
        { "FSRenderProjectorShadowAvatarInterval", CS, VN },
        { "FSRenderProjectorShadowAvatarNearCamera", CL, VN },
        { "FSRenderCloudShadows", CL, VM },
        { "FSRenderCloudShadowStrength", CL, VM },
        { "FSRenderCloudShadowSoftness", CL, VM },
        { "FSRenderPhotoShadows", CM, VL },
        { "FSRenderPhotoShadowsFrames", CL, VM },
        { "FSRenderPhotoShadowsSnapshotFrames", CH, VM },
        { "FSRenderPhotoShadowsSoftness", CL, VM },
        { "FSRenderScreenSpaceShadows", CL, VM },
        { "FSRenderScreenSpaceShadowsHalfRes", CS, VN },
        { "FSRenderScreenSpaceShadowsLength", CL, VM },
        { "FSRenderScreenSpaceShadowsThickness", CL, VN },
        { "FSRenderScreenSpaceShadowsStrength", CL, VM },
        { "FSRenderScreenSpaceShadowsBias", CL, VN },
        { "FSRenderShadowSmoothFade", CL, VM },
        { "FSRenderShadowFadeLength", CL, VM },
        { "FSRenderShadowCascadeBand", CS, VM },
        { "FSRenderColoredShadows", CM, VM },
        { "FSRenderColoredShadowAbsorption", CL, VM },
        { "FSRenderColoredShadowsProjectors", CM, VM },
        { "FSRenderSpotShadowCount", CH, VM },
        { "RenderSpotShadowMaxResolution", CS, VN },
        { "RenderAvatarShadowDetail", CM, VM },
        { "FSRenderShadowSmoothPCF", CL, VM },
        { "FSRenderLocalLightShadowAvatarDistance", CS, VN },
        { "FSRenderLocalLightShadowNearClip", CL, VN },
        { "FSRenderLocalLightShadowRiggedLOD", CL, VN },
        { "FSRenderProjectorShadowAvatarDistance", CS, VN },
        { "FSPerfShadowSinglePassAlpha", CS, VN },
        { "FSPerfShadowCacheScroll", CS, VN },
        { "FSPerfShadowCachePartial", CS, VN },

        // Textures
        { "FSDecodedTextureCache", CS, VN },
        { "FSDecodedTextureCacheMode", CL, VN },
        { "FSDecodedTextureCacheRegions", CL, VN },
        { "FSDecodedTextureCacheSizeMB", CL, VN },
        { "FSDecodedTextureCacheMinSize", CL, VN },
        { "FSDecodedTextureCacheUncompressed", CS, VN },
        { "FSPrioritizeTextureDecodes", CS, VN },
        { "FSLowPriorityTextureThreads", CS, VN },
        { "FSTextureUseLiveVRAM", CL, VN },
        { "FSTextureBiasSoftZone", CL, VN },
        { "FSTextureVRAMTargetFraction", CL, VN },
        { "FSPerfTextureUploadPBO", CS, VN },
        { "FSPerfTextureUploadBudgetMB", CS, VN },
        { "RenderTextureMemoryUsageBias", CM, VM },
        { "TextureFetchPipelineDiagnostics", CL, VN },
        { "FSTextureFetchSelfHeal", CL, VN },
        { "FSTexturePriorityHiddenFaces", CL, VM },
        { "FSTexturePriorityHiddenGrace", CL, VN },
        { "FSTexturePriorityGLTFScale", CL, VM },
        { "FSTextureAvatarSmallParts", CL, VM },
        { "FSTextureAvatarSmallPartsSize", CL, VN },
        { "FSTextureOccludedDiscard", CL, VN },
        { "FSTextureBiasRamp", CL, VL },
        { "FSTextureMaterialMapReduce", CS, VM },
        { "FSTextureMaterialMapDistance", CS, VN },
        { "FSTextureReleaseFaceless", CS, VL },
        { "FSTextureReleaseFacelessDelay", CS, VN },
        { "FSRenderTextureCompress", CS, VN },
        { "FSRenderTextureCompressNormals", CS, VN },
        { "FSDecodedTextureCacheSkipAvatars", CS, VN },
        { "FSTextureNewlyVisibleFirst", CL, VN },
        { "FSTextureVisibleFirstMax", CL, VN },
        { "FSPerfTextureSweepSeconds", CS, VN },
        { "FSTextureExactByteRanges", CS, VN },
        { "FSTextureFetchRestOfFile", CL, VN },
        { "FSPerfTextureUploadRingMB", CL, VN },
        { "FSPerfTextureThreadUploadRate", CL, VN },
        { "FSPerfTextureUploadFullRoomMB", CL, VN },
        { "FSTextureUseDXGIVRAM", CL, VN },
        { "FSTextureVRAMReserveMB", CL, VN },
        { "FSTextureVRAMPagingFloorMB", CL, VN },
        { "FSTextureMaxDiscardBias", CS, VN },
        { "FSTextureBiasHoldSeconds", CL, VN },
        { "FSTextureBiasDistanceScale", CS, VN },
        { "FSTextureCameraBoostMaxLevels", CL, VM },
        { "FSTextureDiscardRoundNearest", CS, VN },
        { "FSTextureDownscalesPerFrame", CS, VN },
        { "FSObjectRetentionFollowsTextureBudget", CS, VN },
        { "FSRenderTextureCompressMetallicRoughness", CS, VN },
        { "FSRenderTextureCompressMinSize", CL, VN },
        { "FSRenderTextureCompressPerFrame", CL, VN },

        // Avatar
        { "FSExperimentalRepairAnimations", CL, VN },
        { "FSExperimentalSyncAnimationClock", CL, VN },
        { "FSAvatarCloudFastRetry", CL, VN },
        { "FSAvatarRetryEmptyAppearance", CL, VN },
        { "FSAvatarDropStaleAppearance", CL, VN },
        { "FSFastSelfRez", CL, VN },
        { "FSRenderKeepSelfLoaded", CL, VN },
        { "FSPerfAvatarRankHysteresis", CS, VN },
        { "FSPerfRiggedPaletteCache", CS, VN },
        { "FSPerfAttachmentExtentsCache", CS, VN },
        { "FSPerfParallelSkinPalettes", CS, VN },
        { "FSRenderSkinSSS", CM, VL },
        { "FSRenderSkinSSSStrength", CL, VM },
        { "FSRenderSkinSSSRadius", CL, VM },
        { "FSRenderSkinSSSTint", CL, VM },
        { "FSRenderSkinSSSToneMatch", CL, VM },
        { "FSRenderSkinSSSTranslucency", CL, VM },
        { "FSRenderSkinBakesOnly", CL, VM },
        { "FSRenderSkinDetectMaterial", CL, VM },
        { "FSRenderSkinToneRange", CL, VM },
        { "FSRenderSkinHairFilter", CL, VM },
        { "FSRenderSkinDebug", CL, VN },
        { "FSRenderSkinDualSpecular", CL, VM },
        { "FSRenderSkinSpecularMix", CL, VN },
        { "FSRenderSkinWarmShadows", CL, VM },
        { "FSRenderSkinWarmShadowStrength", CL, VN },
        { "FSRenderSkinTranslucencyLocal", CL, VM },
        { "FSRenderSkinSheen", CL, VN },
        { "FSRenderSkinSheenStrength", CL, VN },
        { "FSRenderSkinAlbedoSplit", CL, VN },
        { "FSRenderSkinAlbedoSplitAmount", CL, VN },
        { "FSRenderSkinEnergy", CL, VN },
        { "FSRenderSkinTapLOD", CS, VN },
        { "FSRenderHairTwoPass", CM, VL },
        { "FSRenderAlphaHybridOIT", CM, VL },
        { "FSRenderHairAlphaThreshold", CL, VM },
        { "FSRenderAvatarTriangleBudget", CS, VN },
        { "FSRenderRiggedLODFactor", CS, VN },
        { "FSRenderCheapAvatarAlphaCrowd", CS, VN },
        { "FSRenderCheapAvatarAlphaCoverage", CS, VN },
        { "FSRenderAlphaFroxelLighting", CL, VM },
        { "FSRenderAvatarTintOpaqueAlpha", CS, VN },
        { "FSRenderAutoMaskRiggedAlpha", CS, VN },
        { "FSRenderAlphaRiggedNoDiscard", CS, VN },
        { "FSRenderAlphaCorePrepass", CS, VN },
        { "FSPerfAlphaCorePrepassAtCut", CS, VL },

        // Performance
        { "FSPerfAlphaResortOnly", CS, VN },
        { "FSPerfRebuildTimeBudget", CS, VN },
        { "FSPerfShadowPointCloudFromCull", CS, VN },
        { "FSPerfShadowCasterCulling", CS, VN },
        { "FSPerfShadowSharedStateSort", CS, VN },
        { "FSPerfRepresentativeFragmentTest", CS, VN },
        { "FSPerfAlphaGlowSkip", CS, VN },
        { "FSRenderOcclusionAfterOpaque", CS, VN },
        { "FSRenderCheapParticles", CS, VL },
        { "FSRenderLowResParticles", CS, VM },
        { "FSRenderLowResParticlesDivisor", CS, VM },
        { "FSRenderCheapAvatarAlpha", CS, VL },
        { "FSRenderCheapAvatarAlphaDistance", CS, VL },
        { "FSPerfLightRescanThrottle", CS, VN },
        { "FSPerfHeroProbeSkipHiddenFaces", CS, VN },
        { "FSRenderMirrorPlanar", CS, VL },
        { "FSRenderMirrorPlanarScale", CM, VM },
        { "FSRenderMirrorPlanarMaxResolution", CM, VM },
        { "FSRenderMirrorDrawDistance", CL, VM },
        { "FSRenderMirrorPlanarAdaptiveRate", CS, VN },
        { "FSRenderMirrorAvatars", CM, VL },
        { "FSPerfProbeUniformCache", CS, VN },
        { "FSPerfBatchedLocalLights", CS, VN },
        { "FSPerfBatchedSpotLights", CS, VN },
        { "FSPerfParallelShadowCull", CS, VN },
        { "FSPerfParallelShadowCullVerify", CH, VN },
        { "FSPerfParallelGeometry", CS, VN },
        { "FSPerfParallelGeometryVerify", CH, VN },
        { "FSPerfParallelGeometryMinVerts", CL, VN },
        { "FSPerfParallelAvatarUpdate", CS, VN },
        { "FSPerfParallelAvatarUpdateVerify", CH, VN },
        { "FSPerfParallelMainCull", CS, VN },
        { "FSPerfParallelMainCullVerify", CH, VN },
        { "FSPerfParallelPostSort", CS, VN },
        { "FSPerfParallelPostSortVerify", CH, VN },
        { "FSPerfParallelPostSortMinGroups", CL, VN },
        { "FSPerfParallelTexturePriority", CS, VN },
        { "FSPerfParallelTexturePriorityVerify", CH, VN },
        { "FSPerfDiskThread", CS, VN },
        { "FSPerfBackgroundVolumeFree", CS, VN },
        { "FSPerfAudioThread", CS, VN },
        { "FSPerfOpenJPEGBufferCacheMB", CS, VN },
        { "FSPerfImageBufferPoolMB", CS, VN },
        { "FSPerfGPUDrivenDraws", CS, VN },
        { "FSPerfGPUDrivenDrawsVerify", CH, VN },
        { "FSPerfGPUDrivenDrawsArenaMB", CL, VN },
        { "FSPerfGPUDrivenPBR", CS, VN },
        { "FSPerfRiggedPaletteBuffer", CS, VN },
        { "FSPerfGPUDrivenRigged", CS, VN },
        { "FSRenderSkinOnce", CS, VN },
        { "FSRenderSkinOnceGPUDriven", CL, VN },
        { "FSRenderSkinOnceMinPasses", CL, VN },
        { "FSRenderSkinOnceBudgetMB", CL, VN },
        { "FSPerfGPUDrivenAlpha", CS, VN },
        { "FSPerfGPUDrivenPBRBindless", CS, VN },
        { "FSPerfGPUDrivenPBRArenaMB", CL, VN },
        { "FSPerfGPUDrivenLegacy", CS, VN },
        { "FSPerfGPUDrivenLegacyArenaMB", CL, VN },
        { "FSPerfGPUDrivenPBRGroupRuns", CS, VN },
        { "FSPerfGPUDrivenMaterials", CS, VN },
        { "FSPerfGPUDrivenMaterialsArenaMB", CL, VN },
        { "FSPerfGPUDrivenShadowAlpha", CS, VN },
        { "FSPerfGPUDrivenShadowAlphaArenaMB", CL, VN },
        { "FSPerfGPUDrivenUploadRing", CS, VN },
        { "FSPerfGPUDrivenSharedMatrices", CS, VN },
        { "FSPerfGPUDrivenBuildCache", CS, VN },
        { "FSRenderGPUOcclusionCulling", CS, VN },
        { "FSPerfSinglePassDownsample", CS, VN },
        { "FSPerfTiledSoftenLight", CS, VN },
        { "FSRenderMergePostPasses", CS, VN },
        { "FSRenderAerialPerspectiveLUT", CS, VN },
        { "FSRenderThread", CS, VN },
        { "FSPerfParallelShaderCompile", CS, VN },
        { "FSRenderUICap", CS, VN },
        { "FSRenderUIIdleRate", CL, VN },
        { "FSPerfParallelTextureEncode", CS, VN },
        { "FSPerfInventoryLazySort", CS, VN },
        { "FSPerfAudioThrottleChecks", CS, VN },
        { "FSPerfInventoryIdleThrottle", CS, VN },
        { "FSPerfHoverPickThrottle", CS, VN },
        { "FSPerfFastRiggedPick", CS, VN },
        { "FSPerfRenderThreadKeepVAOState", CS, VN },
        { "FSPerfGDDArenaSmoothGrowth", CS, VN },
        { "FSPerfGeometryStore", CS, VN },
        { "FSPerfGeometryStoreChunkMB", CL, VN },
        { "FSPerfGeometryStoreVerify", CH, VN },
        { "FSPerfAnimationLOD", CS, VN },
        { "FSPerfAnimationLODScreenSize", CS, VN },
        { "FSPerfAnimationLODMaxPeriod", CS, VN },
        { "FSPerfAnimationLODMinPoseRate", CS, VN },
        { "FSPerfVertexArrayObjects", CS, VN },
        { "FSPerfDSATextureBinds", CS, VN },
        { "FSPerfRebuildNearestFirst", CS, VN },
        { "FSPerfThreadedObjectUpdates", CS, VN },
        { "FSPerfThreadedGeometry", CS, VN },
        { "FSPerfTextureUpdateSlice", CS, VN },
        { "FSPerfTextureUpdateSlicePasses", CS, VN },
        { "FSAutoSizeResources", CS, VN },
        { "RenderReflectionProbeSharedShadows", CS, VN },
        { "RenderReflectionProbeRefreshFrameInterval", CS, VN },
        { "RenderReflectionProbeMinRefresh", CS, VN },
        { "RenderHiddenAvatarUpdatePeriod", CS, VN },
        { "FSRenderLighterWhileMoving", CS, VN },
        { "FSRenderMovingRebuildBudget", CS, VN },
        { "FSRenderMovingLODHold", CS, VM },
        { "FSRenderMovingShadowReduce", CS, VN },
        { "FSRenderMovingTextureBiasHold", CS, VN },
        { "FSRenderMovingShadowHold", CS, VN },
        { "FSRenderMovingShadowCache", CS, VN },
        { "FSRenderMovingProbeHold", CS, VN },
        { "FSRenderAsyncOcclusionReadback", CS, VN },
        { "FSRenderMaxFramesQueued", CL, VN },
        { "FSPerfTiledClusteredLights", CS, VN },
        { "FSPerfGroupRebuildBudgetMs", CS, VN },
        { "FSPerfParallelGDDBuild", CS, VN },
        { "FSPerfParallelGDDBuildMinBatches", CL, VN },
        { "FSRenderThreadFilter", CS, VN },
        { "FSRenderThreadTextureThread", CL, VN },
        { "FSGDDArenaReleaseFreed", CS, VN },
        { "FSGDDArenaTrimAtCap", CS, VN },
        { "FSVBOPoolTightKeepSeconds", CS, VN },
        { "FSPerfPooledAllocator", CS, VN },
        { "FSPerfPooledAllocatorMB", CL, VN },
        { "FSMenuFPSLimit", CS, VN },

        // Logging
        { "FSHitchLogThresholdMs", CL, VN },
        { "FSHitchStackMs", CL, VN },
        { "FSPerfProfileLogInterval", CL, VN },
        { "FSRenderGPUTimings", CM, VN },
        { "FSRenderGPUTimingsInterval", CL, VN },
        { "FSRenderThreadCheck", CM, VN },
        { "FSRenderThreadCallStats", CL, VN },
        { "FSPerfGPUDrivenPBRStats", CL, VN },
        { "FSPerfGPUDrivenLegacyStats", CL, VN },
        { "FSPerfSkinOnceStats", CL, VN },
        { "FSPerfGPUDrivenMaterialsStats", CL, VN },
        { "FSPerfShadowBatchStats", CL, VN },
        { "FSPerfGPUDrivenPBRVerify", CH, VN },
        { "FSPerfGPUDrivenLegacyVerify", CH, VN },
        { "FSPerfGPUDrivenMaterialsVerify", CH, VN },
        { "FSRenderVRSLogInterval", CL, VN },
        { "FSDebugReflectionProbeCulls", CL, VN },
        { "FSDiagnosticsGPUWork", CL, VN },
        { "FSRenderUICapStats", CL, VN },
        { "FSRenderMotionStats", CL, VN },
        { "FSPerfGPUDrivenAlphaStats", CL, VN },
        { "FSRenderWaterRippleStats", CM, VN },
        { "FSLogNewObjectJumps", CL, VN },
        { "FSRenderWindEffectsStats", CL, VN },
        { "FSRenderTAADebug", CL, VN },
        { "FSRenderJitterDebug", CL, VN },
        { "FSRenderLocalLightShadowDebug", CL, VN },
        { "FSDebugDuplicateSeedCaps", CL, VN },
    };

    const LLColor4& costColor(Cost cost)
    {
        static const LLColor4 colors[(S32)Cost::Count] =
        {
            LLColor4(0.25f, 0.65f, 1.f, 1.f),   // saves time: blue
            LLColor4(0.3f, 0.8f, 0.3f, 1.f),    // low: green
            LLColor4(0.95f, 0.8f, 0.2f, 1.f),   // moderate: yellow
            LLColor4(0.9f, 0.25f, 0.2f, 1.f)    // high: red
        };
        return colors[(S32)cost];
    }

    const LLColor4& visualColor(VisualImpact visual)
    {
        static const LLColor4 colors[(S32)VisualImpact::Count] =
        {
            LLColor4(0.3f, 0.8f, 0.3f, 1.f),    // large: green
            LLColor4(0.95f, 0.8f, 0.2f, 1.f),   // moderate: yellow
            LLColor4(0.55f, 0.55f, 0.55f, 1.f)  // little or none: grey
        };
        return colors[(S32)visual];
    }

    constexpr F32 CIRCLE_RADIUS = 4.f;
    constexpr S32 SQUARE_SIZE = 8;
    constexpr S32 MARK_GAP = 3;    // between the circle and the square
    constexpr S32 MARK_HEIGHT = 10;
    constexpr S32 MARK_WIDTH = (S32)(2.f * CIRCLE_RADIUS) + MARK_GAP + SQUARE_SIZE;
    constexpr S32 RIGHT_MARGIN = 1; // controls on the tabs end 20 pixels before the panel edge

    // A darker outline keeps the marks readable on light and dark skins alike
    void drawCircle(F32 center_x, F32 center_y, const LLColor4& color, F32 alpha)
    {
        gGL.color4f(color.mV[VRED], color.mV[VGREEN], color.mV[VBLUE], alpha);
        gl_circle_2d(center_x, center_y, CIRCLE_RADIUS, 16, true);
        gGL.color4f(color.mV[VRED] * 0.5f, color.mV[VGREEN] * 0.5f, color.mV[VBLUE] * 0.5f, alpha);
        gl_circle_2d(center_x, center_y, CIRCLE_RADIUS, 16, false);
    }

    void drawSquare(S32 left, S32 center_y, const LLColor4& color, F32 alpha)
    {
        const S32 top = center_y + SQUARE_SIZE / 2;
        const S32 right = left + SQUARE_SIZE;
        const S32 bottom = top - SQUARE_SIZE;
        gl_rect_2d(left, top, right, bottom, LLColor4(color.mV[VRED], color.mV[VGREEN], color.mV[VBLUE], alpha), true);
        gl_rect_2d(left, top, right, bottom,
                   LLColor4(color.mV[VRED] * 0.5f, color.mV[VGREEN] * 0.5f, color.mV[VBLUE] * 0.5f, alpha), false);
    }

    const char* const COST_STRINGS[(S32)Cost::Count] =
    {
        "indicator_cost_saves", "indicator_cost_low", "indicator_cost_moderate", "indicator_cost_high"
    };
    const char* const VISUAL_STRINGS[(S32)VisualImpact::Count] =
    {
        "indicator_visual_large", "indicator_visual_moderate", "indicator_visual_none"
    };

    std::string panelString(LLPanel* panel, const char* name)
    {
        return panel->hasString(name) ? panel->getString(name) : std::string();
    }

    // Draws "Cost: o saves o low ... VisualImpact: [] large ..." on one line
    class IndicatorLegend : public LLView
    {
    public:
        IndicatorLegend(const LLView::Params& p, LLPanel* panel)
        :   LLView(p)
        {
            mCostLabel = panelString(panel, "indicator_legend_cost");
            mVisualLabel = panelString(panel, "indicator_legend_visual");
            for (S32 i = 0; i < (S32)Cost::Count; ++i)
            {
                mCostNames[i] = panelString(panel, COST_STRINGS[i]);
            }
            for (S32 i = 0; i < (S32)VisualImpact::Count; ++i)
            {
                mVisualNames[i] = panelString(panel, VISUAL_STRINGS[i]);
            }
        }

        void draw() override
        {
            const LLFontGL* font = LLFontGL::getFontSansSerifSmall();
            const LLColor4 text_color = LLUIColorTable::instance().getColor("LabelTextColor");
            const F32 alpha = getDrawContext().mAlpha;
            const S32 center_y = getRect().getHeight() / 2;
            constexpr S32 SHAPE_TEXT_GAP = 3;
            constexpr S32 ITEM_GAP = 9;
            constexpr S32 GROUP_GAP = 20;
            S32 x = 0;

            auto text = [&](const std::string& label)
            {
                font->renderUTF8(label, 0, x, center_y, text_color % alpha, LLFontGL::LEFT, LLFontGL::VCENTER);
                x += font->getWidth(label);
            };

            text(mCostLabel);
            for (S32 i = 0; i < (S32)Cost::Count; ++i)
            {
                x += ITEM_GAP;
                drawCircle((F32)x + CIRCLE_RADIUS, (F32)center_y, costColor((Cost)i), alpha);
                x += (S32)(2.f * CIRCLE_RADIUS) + SHAPE_TEXT_GAP;
                text(mCostNames[i]);
            }

            x += GROUP_GAP;
            text(mVisualLabel);
            for (S32 i = 0; i < (S32)VisualImpact::Count; ++i)
            {
                x += ITEM_GAP;
                drawSquare(x, center_y, visualColor((VisualImpact)i), alpha);
                x += SQUARE_SIZE + SHAPE_TEXT_GAP;
                text(mVisualNames[i]);
            }
        }

    private:
        std::string mCostLabel;
        std::string mVisualLabel;
        std::string mCostNames[(S32)Cost::Count];
        std::string mVisualNames[(S32)VisualImpact::Count];
    };
}

// The circle and square beside one control
class FSSettingIndicator : public LLView
{
public:
    FSSettingIndicator(const LLView::Params& p, LLUICtrl* ctrl, Cost cost, VisualImpact visual)
    :   LLView(p),
        mCtrl(ctrl->getHandle()),
        mCost(cost),
        mVisual(visual)
    {
    }

    LLUICtrl* getCtrl() const { return mCtrl.get(); }

    void draw() override
    {
        // Dimmed with the control while it is disabled
        const LLUICtrl* ctrl = mCtrl.get();
        const F32 alpha = getDrawContext().mAlpha * ((ctrl && ctrl->getEnabled()) ? 1.f : 0.4f);
        const S32 center_y = getRect().getHeight() / 2;
        drawCircle(CIRCLE_RADIUS, (F32)center_y, costColor(mCost), alpha);
        drawSquare((S32)(2.f * CIRCLE_RADIUS) + MARK_GAP, center_y, visualColor(mVisual), alpha);
    }

private:
    LLHandle<LLUICtrl> mCtrl;
    Cost mCost;
    VisualImpact mVisual;
};

void FSExperimentalIndicators::build(LLPanel* panel)
{
    std::unordered_map<std::string, const Rating*> ratings;
    for (const Rating& rating : RATINGS)
    {
        ratings.emplace(rating.mSetting, &rating);
    }

    // Collect first: adding the marks while walking would change the child lists being walked
    std::vector<std::pair<LLUICtrl*, const Rating*>> rated;
    std::list<LLView*> view_stack{ panel };
    while (!view_stack.empty())
    {
        LLView* view = view_stack.front();
        view_stack.pop_front();
        if (LLUICtrl* ctrl = dynamic_cast<LLUICtrl*>(view))
        {
            if (LLControlVariable* control = ctrl->getControlVariable())
            {
                auto it = ratings.find(control->getName());
                if (it != ratings.end() && ctrl->getParent())
                {
                    rated.emplace_back(ctrl, it->second);
                }
            }
        }
        for (LLView* child : *view->getChildList())
        {
            view_stack.push_back(child);
        }
    }

    for (const auto& [ctrl, rating] : rated)
    {
        LLStringUtil::format_map_t args;
        args["[COST]"] = panelString(panel, COST_STRINGS[(S32)rating->mCost]);
        args["[VISUAL]"] = panelString(panel, VISUAL_STRINGS[(S32)rating->mVisual]);

        LLView::Params p;
        p.name("setting_indicator");
        p.mouse_opaque(true);
        p.follows.flags(FOLLOWS_LEFT | FOLLOWS_TOP);
        p.rect(LLRect(0, MARK_HEIGHT, MARK_WIDTH, 0));
        if (panel->hasString("indicator_tooltip"))
        {
            p.tool_tip(panel->getString("indicator_tooltip", args));
        }
        FSSettingIndicator* indicator = new FSSettingIndicator(p, ctrl, rating->mCost, rating->mVisual);
        ctrl->getParent()->addChild(indicator);
        mIndicators.push_back(indicator);
    }

    if (LLView* holder = panel->findChild<LLView>("experimental_indicator_legend"))
    {
        LLView::Params p;
        p.name("indicator_legend");
        p.mouse_opaque(false); // the holder shows the explanation as its tooltip
        p.follows.flags(FOLLOWS_ALL);
        p.rect(holder->getLocalRect());
        holder->addChild(new IndicatorLegend(p, panel));
    }

    update();
}

void FSExperimentalIndicators::update()
{
    for (FSSettingIndicator* indicator : mIndicators)
    {
        LLUICtrl* ctrl = indicator->getCtrl();
        LLView* parent = indicator->getParent();
        const bool show = ctrl && parent && ctrl->getVisible();
        if (show)
        {
            // In a fixed column at the right edge of the panel holding the control, level with
            // the middle of the control
            LLRect ctrl_rect;
            ctrl->localRectToOtherView(ctrl->getLocalRect(), &ctrl_rect, parent);
            LLRect rect;
            rect.setLeftTopAndSize(parent->getRect().getWidth() - MARK_WIDTH - RIGHT_MARGIN,
                                   ctrl_rect.getCenterY() + MARK_HEIGHT / 2, MARK_WIDTH, MARK_HEIGHT);
            if (rect != indicator->getRect())
            {
                indicator->setRect(rect);
            }
        }
        if (indicator->getVisible() != show)
        {
            indicator->setVisible(show);
        }
    }
}
