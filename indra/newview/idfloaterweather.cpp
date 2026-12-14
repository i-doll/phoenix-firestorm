/**
 * @file idfloaterweather.cpp
 * @brief <ID> Weather window.
 *
 * Part of Five's custom Firestorm fork.
 */

#include "llviewerprecompiledheaders.h"

#include "idfloaterweather.h"

#include "idfloatervolumetricclouds.h"
#include "llbutton.h"
#include "llcallbacklist.h"
#include "llcheckboxctrl.h"
#include "llcolorswatch.h"
#include "llcombobox.h"
#include "lllineeditor.h"
#include "llnotificationsutil.h"
#include "llpanel.h"
#include "llscrollcontainer.h"
#include "llsliderctrl.h"
#include "lltextbox.h"
#include "lluictrlfactory.h"

#include <algorithm>
#include <cmath>

namespace
{
    constexpr IDWeatherPreset BUILT_IN[] = {
        IDWeatherPreset::Clear, IDWeatherPreset::BloodRain, IDWeatherPreset::Ash,
        IDWeatherPreset::AcidRain, IDWeatherPreset::DustStorm, IDWeatherPreset::Autumn };
    const char* const BUILT_IN_BUTTONS[] = { "preset_clear", "preset_blood_rain", "preset_ash",
                                             "preset_acid_rain", "preset_dust_storm", "preset_autumn" };
    static_assert(LL_ARRAY_SIZE(BUILT_IN) == LL_ARRAY_SIZE(BUILT_IN_BUTTONS));

    const char* const COMPASS_STRINGS[] = { "compass_n", "compass_ne", "compass_e", "compass_se",
                                            "compass_s", "compass_sw", "compass_w", "compass_nw" };

    constexpr S32 SAVED_ROW_H = 24;
    constexpr S32 SAVED_DELETE_W = 70;
    constexpr S32 SAVED_SCROLLBAR_W = 16;
    constexpr F32 DIRECTION_STEP = 5.f;
    constexpr S32 SNOW_ROWS_H = 104;
    constexpr F32 FOOTPRINTS_REACH_STEP = 8.f;
    constexpr F32 FOG_HEIGHT_MIN = 1.f;
    constexpr F32 FOG_HEIGHT_MAX = 60.f;
    constexpr F32 FOG_ANISOTROPY_MAX = 0.9f;

    F32 fogHeightMetres(F32 slider)
    {
        return std::exp(lerp(std::log(FOG_HEIGHT_MIN), std::log(FOG_HEIGHT_MAX), llclamp(slider, 0.f, 1.f)));
    }

    F32 fogHeightSlider(F32 metres)
    {
        const F32 lo = std::log(FOG_HEIGHT_MIN);
        return llclamp((std::log(llclamp(metres, FOG_HEIGHT_MIN, FOG_HEIGHT_MAX)) - lo) / (std::log(FOG_HEIGHT_MAX) - lo), 0.f, 1.f);
    }

    const char* const WIND_ROWS[] = { "wind_check", "follow_check", "wind_north_label", "wind_dial",
                                      "wind_summary", "lulls_slider", "lulls_word", "gusts_slider",
                                      "gusts_word", "from_slider", "thunder_label", "thunder_check",
                                      "thunder_frequency_slider", "thunder_frequency_word", "thunder_snow_note",
                                      "aurora_label", "aurora_check", "aurora_intensity_slider", "aurora_intensity_word", "aurora_north_label", "aurora_dial",
                                      "aurora_direction_word", "aurora_height_slider", "aurora_height_word", "aurora_colours_label", "aurora_colours_combo", "aurora_note",
                                      "fog_label", "fog_check", "fog_tier_label", "fog_tier_combo", "fog_density_slider", "fog_density_word",
                                      "fog_height_slider", "fog_height_word", "fog_drift_slider", "fog_drift_word", "fog_glow_slider", "fog_glow_word",
                                      "fog_from_sky_check", "fog_follow_sky_check", "fog_colour_swatch", "fog_follows_fall_check",
                                      "debris_label", "debris_check", "debris_kind_label", "debris_kind_combo", "debris_density_slider",
                                      "debris_density_word", "debris_stream_check", "tumbleweeds_check" };

    F32 snapDirection(F32 degrees)
    {
        const F32 snapped = std::round(degrees / DIRECTION_STEP) * DIRECTION_STEP;
        return std::fmod(std::fmod(snapped, 360.f) + 360.f, 360.f);
    }
}

IDFloaterWeather::IDFloaterWeather(const LLSD& key)
    : LLFloater(key)
{
}

bool IDFloaterWeather::postBuild()
{
    mSummaryText = getChild<LLTextBox>("summary_text");
    mEnabledCheck = getChild<LLCheckBoxCtrl>("enabled_check");
    mReasonText = getChild<LLTextBox>("reason_text");
    mSavedScroll = getChild<LLScrollContainer>("saved_scroll");
    mSavedPanel = getChild<LLPanel>("saved_panel");
    mNameEditor = getChild<LLLineEditor>("name_editor");
    mSaveBtn = getChild<LLButton>("save_btn");
    mWindCheck = getChild<LLCheckBoxCtrl>("wind_check");
    mFollowCheck = getChild<LLCheckBoxCtrl>("follow_check");
    mWindDial = getChild<IDCloudCompassDial>("wind_dial");
    mWindSummary = getChild<LLTextBox>("wind_summary");
    mLullsSlider = getChild<LLSliderCtrl>("lulls_slider");
    mLullsWord = getChild<LLTextBox>("lulls_word");
    mGustsSlider = getChild<LLSliderCtrl>("gusts_slider");
    mGustsWord = getChild<LLTextBox>("gusts_word");
    mFromSlider = getChild<LLSliderCtrl>("from_slider");
    mQualityCombo = getChild<LLComboBox>("quality_combo");
    mShelterCheck = getChild<LLCheckBoxCtrl>("shelter_check");
    mFallingCheck = getChild<LLCheckBoxCtrl>("falling_check");
    mPrecipitationCombo = getChild<LLComboBox>("precipitation_combo");
    mAmountSlider = getChild<LLSliderCtrl>("amount_slider");
    mAmountWord = getChild<LLTextBox>("amount_word");
    mSnowSizeSlider = getChild<LLSliderCtrl>("snow_size_slider");
    mSnowSizeWord = getChild<LLTextBox>("snow_size_word");
    mTintLabel = getChild<LLTextBox>("tint_label");
    mTintSwatch = getChild<LLColorSwatchCtrl>("tint_swatch");
    mOpacitySlider = getChild<LLSliderCtrl>("opacity_slider");
    mOpacityWord = getChild<LLTextBox>("opacity_word");
    mThicknessSlider = getChild<LLSliderCtrl>("thickness_slider");
    mThicknessWord = getChild<LLTextBox>("thickness_word");
    mFallSpeedSlider = getChild<LLSliderCtrl>("fall_speed_slider");
    mFallSpeedWord = getChild<LLTextBox>("fall_speed_word");
    mFlutterSlider = getChild<LLSliderCtrl>("flutter_slider");
    mFlutterWord = getChild<LLTextBox>("flutter_word");
    mPuddlesCheck = getChild<LLCheckBoxCtrl>("puddles_check");
    mPuddleDistanceSlider = getChild<LLSliderCtrl>("puddle_distance_slider");
    mPuddleDistanceWord = getChild<LLTextBox>("puddle_distance_word");
    mIceCheck = getChild<LLCheckBoxCtrl>("ice_check");
    mCleanUpBtn = getChild<LLButton>("clean_up_btn");
    mSnowSettlesCheck = getChild<LLCheckBoxCtrl>("snow_settles_check");
    mSnowOnAvatarsCheck = getChild<LLCheckBoxCtrl>("snow_on_avatars_check");
    mSnowDistanceSlider = getChild<LLSliderCtrl>("snow_distance_slider");
    mSnowDistanceWord = getChild<LLTextBox>("snow_distance_word");
    mSnowFootprintsCheck = getChild<LLCheckBoxCtrl>("snow_footprints_check");
    mSnowFootprintsReachSlider = getChild<LLSliderCtrl>("snow_footprints_reach_slider");
    mSnowFootprintsReachWord = getChild<LLTextBox>("snow_footprints_reach_word");
    mSnowDeepCheck = getChild<LLCheckBoxCtrl>("snow_deep_check");
    mSnowDeepReachSlider = getChild<LLSliderCtrl>("snow_deep_reach_slider");
    mSnowDeepReachWord = getChild<LLTextBox>("snow_deep_reach_word");
    mMeltsCheck = getChild<LLCheckBoxCtrl>("melts_check");
    mFillSnowBtn = getChild<LLButton>("fill_snow_btn");
    mThunderCheck = getChild<LLCheckBoxCtrl>("thunder_check");
    mThunderFrequencySlider = getChild<LLSliderCtrl>("thunder_frequency_slider");
    mThunderFrequencyWord = getChild<LLTextBox>("thunder_frequency_word");
    mThunderSnowNote = getChild<LLTextBox>("thunder_snow_note");
    mAuroraCheck = getChild<LLCheckBoxCtrl>("aurora_check");
    mAuroraIntensitySlider = getChild<LLSliderCtrl>("aurora_intensity_slider");
    mAuroraIntensityWord = getChild<LLTextBox>("aurora_intensity_word");
    mAuroraDial = getChild<IDCloudCompassDial>("aurora_dial");
    mAuroraDirectionWord = getChild<LLTextBox>("aurora_direction_word");
    mAuroraHeightSlider = getChild<LLSliderCtrl>("aurora_height_slider");
    mAuroraHeightWord = getChild<LLTextBox>("aurora_height_word");
    mAuroraColoursCombo = getChild<LLComboBox>("aurora_colours_combo");
    mFogCheck = getChild<LLCheckBoxCtrl>("fog_check");
    mFogTierCombo = getChild<LLComboBox>("fog_tier_combo");
    mFogDensitySlider = getChild<LLSliderCtrl>("fog_density_slider");
    mFogDensityWord = getChild<LLTextBox>("fog_density_word");
    mFogHeightSlider = getChild<LLSliderCtrl>("fog_height_slider");
    mFogHeightWord = getChild<LLTextBox>("fog_height_word");
    mFogDriftSlider = getChild<LLSliderCtrl>("fog_drift_slider");
    mFogDriftWord = getChild<LLTextBox>("fog_drift_word");
    mFogGlowSlider = getChild<LLSliderCtrl>("fog_glow_slider");
    mFogGlowWord = getChild<LLTextBox>("fog_glow_word");
    mFogFromSkyCheck = getChild<LLCheckBoxCtrl>("fog_from_sky_check");
    mFogFollowSkyCheck = getChild<LLCheckBoxCtrl>("fog_follow_sky_check");
    mFogColourSwatch = getChild<LLColorSwatchCtrl>("fog_colour_swatch");
    mFogFollowsFallCheck = getChild<LLCheckBoxCtrl>("fog_follows_fall_check");
    mDebrisCheck = getChild<LLCheckBoxCtrl>("debris_check");
    mDebrisKindCombo = getChild<LLComboBox>("debris_kind_combo");
    mDebrisDensitySlider = getChild<LLSliderCtrl>("debris_density_slider");
    mDebrisDensityWord = getChild<LLTextBox>("debris_density_word");
    mDebrisStreamCheck = getChild<LLCheckBoxCtrl>("debris_stream_check");
    mTumbleweedsCheck = getChild<LLCheckBoxCtrl>("tumbleweeds_check");
    mWeatherPanel = getChild<LLPanel>("weather_panel");

    mPanelHeight = mWeatherPanel->getRect().getHeight();
    for (const char* name : WIND_ROWS)
    {
        LLView* row = getChild<LLView>(name);
        mWindRows.push_back({ row, mPanelHeight - row->getRect().mTop });
    }

    for (size_t i = 0; i < LL_ARRAY_SIZE(BUILT_IN); ++i)
    {
        const IDWeatherPreset preset = BUILT_IN[i];
        getChild<LLButton>(BUILT_IN_BUTTONS[i])->setCommitCallback([this, preset](LLUICtrl*, const LLSD&)
        {
            onBuiltIn(preset);
        });
    }

    mNameEditor->setMaxTextLength(static_cast<S32>(IDWeatherPresets::NAME_LENGTH_MAX));
    mNameEditor->setCommitCallback([this](LLUICtrl*, const LLSD&) { onSave(); });
    mSaveBtn->setCommitCallback([this](LLUICtrl*, const LLSD&) { onSave(); });

    mWindCheck->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        const bool on = mWindCheck->getValue().asBoolean();
        edit([on](IDWeatherSettings& s) { s.mWindOn = on; });
    });
    mFollowCheck->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        const bool on = mFollowCheck->getValue().asBoolean();
        edit([on](IDWeatherSettings& s) { s.mWindFollowRegion = on; });
    });
    mWindDial->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        const F32 v = snapDirection(static_cast<F32>(mWindDial->getValue().asReal()));
        edit([v](IDWeatherSettings& s) { s.mWindFrom = v; });
    });
    mLullsSlider->setCommitCallback([this](LLUICtrl*, const LLSD&) { onLullsChanged(); });
    mGustsSlider->setCommitCallback([this](LLUICtrl*, const LLSD&) { onGustsChanged(); });
    mFromSlider->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        const F32 v = snapDirection(mFromSlider->getValueF32());
        edit([v](IDWeatherSettings& s) { s.mWindFrom = v; });
    });
    mQualityCombo->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        const S32 index = llclamp(mQualityCombo->getCurrentIndex(), 0, 2);
        edit([index](IDWeatherSettings& s) { s.mQuality = static_cast<IDWeatherQuality>(index); });
    });

    mFallingCheck->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        const bool on = mFallingCheck->getValue().asBoolean();
        edit([on](IDWeatherSettings& s) { s.mPrecipitationOn = on; });
    });
    mPrecipitationCombo->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        const bool snow = mPrecipitationCombo->getCurrentIndex() == 1;
        edit([snow](IDWeatherSettings& s)
        {
            s.mPrecipitation = snow ? IDPrecipitation::Snow : IDPrecipitation::Rain;
        });
    });
    mAmountSlider->setCommitCallback([this](LLUICtrl*, const LLSD&) { editFloat(mAmountSlider->getValueF32(), &IDWeatherSettings::mAmount); });
    mSnowSizeSlider->setCommitCallback([this](LLUICtrl*, const LLSD&) { editFloat(mSnowSizeSlider->getValueF32(), &IDWeatherSettings::mSnowSize); });
    mTintSwatch->setCommitCallback([this](LLUICtrl*, const LLSD&) { onTintChanged(); });
    mOpacitySlider->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        editFloat(mOpacitySlider->getValueF32(), mSnowing ? &IDWeatherSettings::mSnowOpacity : &IDWeatherSettings::mRainOpacity);
    });
    mThicknessSlider->setCommitCallback([this](LLUICtrl*, const LLSD&) { editFloat(mThicknessSlider->getValueF32(), &IDWeatherSettings::mLiquidThickness); });
    mFallSpeedSlider->setCommitCallback([this](LLUICtrl*, const LLSD&) { editFloat(mFallSpeedSlider->getValueF32(), &IDWeatherSettings::mFallSpeed); });
    mFlutterSlider->setCommitCallback([this](LLUICtrl*, const LLSD&) { editFloat(mFlutterSlider->getValueF32(), &IDWeatherSettings::mFlutter); });

    mPuddlesCheck->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        const bool on = mPuddlesCheck->getValue().asBoolean();
        edit([on](IDWeatherSettings& s) { s.mPuddles = on; });
    });
    mPuddleDistanceSlider->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        editFloat(std::round(mPuddleDistanceSlider->getValueF32()), &IDWeatherSettings::mPuddleDistance);
    });
    mIceCheck->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        const bool on = mIceCheck->getValue().asBoolean();
        edit([on](IDWeatherSettings& s) { s.mIce = on; });
    });
    mSnowSettlesCheck->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        const bool on = mSnowSettlesCheck->getValue().asBoolean();
        edit([on](IDWeatherSettings& s) { s.mSnowSettles = on; });
    });
    mSnowDistanceSlider->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        editFloat(std::round(mSnowDistanceSlider->getValueF32()), &IDWeatherSettings::mSnowDistance);
    });
    mSnowFootprintsCheck->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        const bool on = mSnowFootprintsCheck->getValue().asBoolean();
        edit([on](IDWeatherSettings& s) { s.mSnowFootprints = on; });
    });
    mSnowFootprintsReachSlider->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        const F32 v = std::round(mSnowFootprintsReachSlider->getValueF32() / FOOTPRINTS_REACH_STEP) * FOOTPRINTS_REACH_STEP;
        editFloat(v, &IDWeatherSettings::mSnowFootprintsReach);
    });
    mSnowDeepCheck->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        const bool on = mSnowDeepCheck->getValue().asBoolean();
        edit([on](IDWeatherSettings& s) { s.mSnowDeep = on; });
    });
    mSnowDeepReachSlider->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        editFloat(std::round(mSnowDeepReachSlider->getValueF32()), &IDWeatherSettings::mSnowDeepReach);
    });
    mSnowOnAvatarsCheck->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        const bool on = mSnowOnAvatarsCheck->getValue().asBoolean();
        edit([on](IDWeatherSettings& s) { s.mSnowOnAvatars = on; });
    });
    mMeltsCheck->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        const bool on = mMeltsCheck->getValue().asBoolean();
        edit([on](IDWeatherSettings& s) { s.mFallMelts = on; });
    });
    mCleanUpBtn->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        if (IDWeather::instance().editable())
        {
            IDWeather::instance().cleanGround();
            IDWeather::instance().cleanAvatarSnow();
        }
    });
    mFillSnowBtn->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        const IDWeatherSettings& s = IDWeather::instance().settings();
        if (IDWeather::instance().editable() && s.mEnabled && s.mPrecipitationOn && s.mSnowSettles)
        {
            IDWeather::instance().fillSnow();
        }
    });

    mThunderCheck->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        const bool on = mThunderCheck->getValue().asBoolean();
        edit([on](IDWeatherSettings& s) { s.mThunder = on; });
    });
    mThunderFrequencySlider->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        editFloat(llclamp(mThunderFrequencySlider->getValueF32(), 0.f, 1.f), &IDWeatherSettings::mThunderFrequency);
    });

    mAuroraCheck->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        const bool on = mAuroraCheck->getValue().asBoolean();
        edit([on](IDWeatherSettings& s) { s.mAurora = on; });
    });
    mAuroraIntensitySlider->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        editFloat(llclamp(mAuroraIntensitySlider->getValueF32(), 0.f, 1.f), &IDWeatherSettings::mAuroraIntensity);
    });
    mAuroraDial->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        const F32 v = snapDirection(static_cast<F32>(mAuroraDial->getValue().asReal()));
        editFloat(v, &IDWeatherSettings::mAuroraHeading);
    });
    mAuroraHeightSlider->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        editFloat(llclamp(mAuroraHeightSlider->getValueF32(), 0.f, 1.f), &IDWeatherSettings::mAuroraHeight);
    });
    mAuroraColoursCombo->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        const S32 index = llclamp(mAuroraColoursCombo->getCurrentIndex(), 0, 3);
        edit([index](IDWeatherSettings& s) { s.mAuroraColours = static_cast<IDAuroraColours>(index); });
    });

    mFogCheck->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        const bool on = mFogCheck->getValue().asBoolean();
        edit([on](IDWeatherSettings& s) { s.mFogOn = on; });
    });
    mFogTierCombo->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        const S32 index = llclamp(mFogTierCombo->getCurrentIndex(), 0, 2);
        edit([index](IDWeatherSettings& s) { s.mFogTier = static_cast<IDFogTier>(index); });
    });
    mFogDensitySlider->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        editFloat(llclamp(mFogDensitySlider->getValueF32(), 0.f, 1.f), &IDWeatherSettings::mFogDensity);
    });
    mFogHeightSlider->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        editFloat(fogHeightMetres(mFogHeightSlider->getValueF32()), &IDWeatherSettings::mFogHeight);
    });
    mFogDriftSlider->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        editFloat(llclamp(mFogDriftSlider->getValueF32(), 0.f, 1.f), &IDWeatherSettings::mFogDrift);
    });
    mFogGlowSlider->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        editFloat(llclamp(mFogGlowSlider->getValueF32(), 0.f, FOG_ANISOTROPY_MAX), &IDWeatherSettings::mFogAnisotropy);
    });
    mFogFromSkyCheck->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        const bool on = mFogFromSkyCheck->getValue().asBoolean();
        edit([on](IDWeatherSettings& s) { s.mFogFromSky = on; });
    });
    mFogFollowSkyCheck->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        const bool on = mFogFollowSkyCheck->getValue().asBoolean();
        edit([on](IDWeatherSettings& s) { s.mFogFollowSky = on; });
    });
    mFogColourSwatch->setCommitCallback([this](LLUICtrl*, const LLSD&) { onFogColourChanged(); });
    mFogFollowsFallCheck->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        const bool on = mFogFollowsFallCheck->getValue().asBoolean();
        edit([on](IDWeatherSettings& s) { s.mFogFollowsFall = on; });
    });

    mDebrisCheck->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        const bool on = mDebrisCheck->getValue().asBoolean();
        edit([on](IDWeatherSettings& s) { s.mDebrisOn = on; });
    });
    mDebrisKindCombo->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        const S32 index = llclamp(mDebrisKindCombo->getCurrentIndex(), 0, 4);
        edit([index](IDWeatherSettings& s) { s.mDebrisKind = static_cast<IDDebrisKind>(index); });
    });
    mDebrisDensitySlider->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        editFloat(llclamp(mDebrisDensitySlider->getValueF32(), 0.f, 1.f), &IDWeatherSettings::mDebrisDensity);
    });
    mDebrisStreamCheck->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        const bool on = mDebrisStreamCheck->getValue().asBoolean();
        edit([on](IDWeatherSettings& s) { s.mDebrisStream = on; });
    });
    mTumbleweedsCheck->setCommitCallback([this](LLUICtrl*, const LLSD&)
    {
        const bool on = mTumbleweedsCheck->getValue().asBoolean();
        edit([on](IDWeatherSettings& s) { s.mTumbleweeds = on; });
    });

    mStateConnection = IDWeather::instance().mChanged.connect([this]() { refreshFromState(); });

    refreshSaved();
    refreshFromState();
    return true;
}

void IDFloaterWeather::onOpen(const LLSD& key)
{
    refreshSaved();
    refreshFromState();
}

void IDFloaterWeather::draw()
{
    const int editable = IDWeather::instance().editable() ? 1 : 0;
    if (editable != mEditable)
    {
        refreshFromState();
    }
    LLFloater::draw();
}

void IDFloaterWeather::edit(const std::function<void(IDWeatherSettings&)>& change)
{
    IDWeather& weather = IDWeather::instance();
    if (!weather.editable())
    {
        refreshFromState();
        return;
    }
    IDWeatherSettings s = weather.settings();
    change(s);
    weather.setSettings(s);
}

void IDFloaterWeather::refreshFromState()
{
    const IDWeatherSettings& s = IDWeather::instance().settings();

    mWindOn = s.mWindOn;
    mFollowRegion = s.mWindFollowRegion;
    mFalling = s.mPrecipitationOn;
    mSnowing = s.mPrecipitation == IDPrecipitation::Snow;

    mWindCheck->setValue(s.mWindOn);
    mFollowCheck->setValue(s.mWindFollowRegion);
    mWindDial->setValue(s.mWindFrom);
    mLullsSlider->setValue(s.mWindMin);
    mGustsSlider->setValue(s.mWindMax);
    mFromSlider->setValue(s.mWindFrom);
    mQualityCombo->setCurrentByIndex(static_cast<S32>(s.mQuality));

    mLullsWord->setText(windWord(s.mWindMin));
    mGustsWord->setText(windWord(s.mWindMax));
    const std::string from = s.mWindFollowRegion ? getString("wind_region") : compassPoint(s.mWindFrom);
    mWindSummary->setText(windWord(s.mWindMax) + " \xC2\xB7 " + from);

    const LLColor3& tint = mSnowing ? s.mSnowTint : s.mRainTint;
    const F32 opacity = mSnowing ? s.mSnowOpacity : s.mRainOpacity;
    mFallingCheck->setValue(s.mPrecipitationOn);
    mPrecipitationCombo->setCurrentByIndex(mSnowing ? 1 : 0);
    mAmountSlider->setValue(s.mAmount);
    mSnowSizeSlider->setValue(s.mSnowSize);
    mTintSwatch->set(LLColor4(tint, 1.f));
    mTintLabel->setText(getString(mSnowing ? "colour_snow" : "colour_rain"));
    mOpacitySlider->setValue(opacity);
    mThicknessSlider->setValue(s.mLiquidThickness);
    mFallSpeedSlider->setValue(s.mFallSpeed);
    mFlutterSlider->setValue(s.mFlutter);

    const auto percent = [](F32 v) { return llformat("%d %%", static_cast<S32>(std::lround(v * 100.f))); };
    mAmountWord->setText(amountWord(mSnowing, s.mAmount));
    mSnowSizeWord->setText(flakeWord(s.mSnowSize));
    mOpacityWord->setText(percent(opacity));
    mThicknessWord->setText(percent(s.mLiquidThickness));
    mFallSpeedWord->setText(percent(s.mFallSpeed));
    mFlutterWord->setText(percent(s.mFlutter));

    mPuddlesCheck->setValue(s.mPuddles);
    mPuddleDistanceSlider->setValue(s.mPuddleDistance);
    mPuddleDistanceWord->setText(llformat("%d m", static_cast<S32>(std::lround(s.mPuddleDistance))));
    mIceCheck->setValue(s.mIce);
    mIceCheck->setVisible(mSnowing);

    mSnowSettlesCheck->setValue(s.mSnowSettles);
    mSnowOnAvatarsCheck->setValue(s.mSnowOnAvatars);
    mSnowDistanceSlider->setValue(s.mSnowDistance);
    mSnowDistanceWord->setText(llformat("%d m", static_cast<S32>(std::lround(s.mSnowDistance))));
    mSnowFootprintsCheck->setValue(s.mSnowFootprints);
    mSnowFootprintsReachSlider->setValue(s.mSnowFootprintsReach);
    mSnowFootprintsReachWord->setText(llformat("%d m", static_cast<S32>(std::lround(s.mSnowFootprintsReach))));
    mSnowDeepCheck->setValue(s.mSnowDeep);
    mSnowDeepReachSlider->setValue(s.mSnowDeepReach);
    mSnowDeepReachWord->setText(llformat("%d m", static_cast<S32>(std::lround(s.mSnowDeepReach))));
    mMeltsCheck->setValue(s.mFallMelts);
    for (LLView* view : { static_cast<LLView*>(mSnowSettlesCheck), static_cast<LLView*>(mSnowOnAvatarsCheck),
                          static_cast<LLView*>(mSnowDistanceSlider),
                          static_cast<LLView*>(mSnowDistanceWord), static_cast<LLView*>(mSnowFootprintsCheck),
                          static_cast<LLView*>(mSnowFootprintsReachSlider), static_cast<LLView*>(mSnowFootprintsReachWord),
                          static_cast<LLView*>(mSnowDeepCheck), static_cast<LLView*>(mSnowDeepReachSlider),
                          static_cast<LLView*>(mSnowDeepReachWord),
                          static_cast<LLView*>(mMeltsCheck), static_cast<LLView*>(mFillSnowBtn) })
    {
        view->setVisible(mSnowing);
    }
    for (LLView* view : { static_cast<LLView*>(mPuddlesCheck), static_cast<LLView*>(mPuddleDistanceSlider),
                          static_cast<LLView*>(mPuddleDistanceWord) })
    {
        view->setVisible(!mSnowing);
    }
    layoutGround();

    mThunderCheck->setValue(s.mThunder);
    mThunderFrequencySlider->setValue(s.mThunderFrequency);
    mThunderFrequencyWord->setText(thunderWord(s.mThunderFrequency));
    mThunderSnowNote->setVisible(mSnowing);

    mAuroraCheck->setValue(s.mAurora);
    mAuroraIntensitySlider->setValue(s.mAuroraIntensity);
    mAuroraIntensityWord->setText(llformat("%d %%", static_cast<S32>(std::lround(s.mAuroraIntensity * 100.f))));
    mAuroraDial->setValue(s.mAuroraHeading);
    mAuroraDirectionWord->setText(compassPoint(s.mAuroraHeading));
    mAuroraHeightSlider->setValue(s.mAuroraHeight);
    mAuroraHeightWord->setText(llformat("%d %%", static_cast<S32>(std::lround(s.mAuroraHeight * 100.f))));
    mAuroraColoursCombo->setCurrentByIndex(static_cast<S32>(s.mAuroraColours));

    mFogCheck->setValue(s.mFogOn);
    mFogTierCombo->setCurrentByIndex(static_cast<S32>(s.mFogTier));
    mFogDensitySlider->setValue(s.mFogDensity);
    mFogDensityWord->setText(fogWord(s.mFogDensity));
    mFogHeightSlider->setValue(fogHeightSlider(s.mFogHeight));
    mFogHeightWord->setText(llformat("%d m", static_cast<S32>(std::lround(s.mFogHeight))));
    mFogDriftSlider->setValue(s.mFogDrift);
    mFogDriftWord->setText(llformat("%d %%", static_cast<S32>(std::lround(s.mFogDrift * 100.f))));
    mFogGlowSlider->setValue(s.mFogAnisotropy);
    mFogGlowWord->setText(llformat("%d %%", static_cast<S32>(std::lround(s.mFogAnisotropy / FOG_ANISOTROPY_MAX * 100.f))));
    mFogFromSkyCheck->setValue(s.mFogFromSky);
    mFogFollowSkyCheck->setValue(s.mFogFollowSky);
    mFogColourSwatch->set(LLColor4(s.mFogColour, 1.f));
    mFogFollowsFallCheck->setValue(s.mFogFollowsFall);

    mDebrisCheck->setValue(s.mDebrisOn);
    mDebrisKindCombo->setCurrentByIndex(static_cast<S32>(s.mDebrisKind));
    mDebrisDensitySlider->setValue(s.mDebrisDensity);
    mDebrisDensityWord->setText(llformat("%d %%", static_cast<S32>(std::lround(s.mDebrisDensity * 100.f))));
    mDebrisStreamCheck->setValue(s.mDebrisStream);
    mTumbleweedsCheck->setValue(s.mTumbleweeds);

    mSnowSizeSlider->setVisible(mSnowing);
    mSnowSizeWord->setVisible(mSnowing);
    mThicknessSlider->setVisible(!mSnowing);
    mThicknessWord->setVisible(!mSnowing);
    mFallSpeedSlider->setVisible(mSnowing);
    mFallSpeedWord->setVisible(mSnowing);
    mFlutterSlider->setVisible(mSnowing);
    mFlutterWord->setVisible(mSnowing);

    updateSummary();
    updateEnabled();
}

void IDFloaterWeather::updateEnabled()
{
    const bool editable = IDWeather::instance().editable();
    mEditable = editable ? 1 : 0;
    mReasonText->setVisible(!editable);

    mEnabledCheck->setEnabled(editable);
    for (const char* button : BUILT_IN_BUTTONS)
    {
        getChild<LLButton>(button)->setEnabled(editable);
    }
    for (LLView* row : *mSavedPanel->getChildList())
    {
        row->setEnabled(editable);
    }
    mNameEditor->setEnabled(editable);
    mSaveBtn->setEnabled(editable);
    mWindCheck->setEnabled(editable);
    mFollowCheck->setEnabled(editable && mWindOn);
    mWindDial->setEnabled(editable && mWindOn && !mFollowRegion);
    mFromSlider->setEnabled(editable && mWindOn && !mFollowRegion);
    mLullsSlider->setEnabled(editable && mWindOn);
    mGustsSlider->setEnabled(editable && mWindOn);
    mQualityCombo->setEnabled(editable);
    mShelterCheck->setEnabled(editable);
    mFallingCheck->setEnabled(editable);
    const bool falling = editable && mFalling;
    for (LLUICtrl* ctrl : { static_cast<LLUICtrl*>(mPrecipitationCombo), static_cast<LLUICtrl*>(mAmountSlider),
                            static_cast<LLUICtrl*>(mSnowSizeSlider), static_cast<LLUICtrl*>(mTintSwatch),
                            static_cast<LLUICtrl*>(mOpacitySlider), static_cast<LLUICtrl*>(mThicknessSlider),
                            static_cast<LLUICtrl*>(mFallSpeedSlider), static_cast<LLUICtrl*>(mFlutterSlider) })
    {
        ctrl->setEnabled(falling);
    }
    mPuddlesCheck->setEnabled(falling);
    mPuddleDistanceSlider->setEnabled(falling);
    mIceCheck->setEnabled(falling && mPuddlesCheck->getValue().asBoolean());
    mCleanUpBtn->setEnabled(editable);

    const IDWeatherSettings& s = IDWeather::instance().settings();
    const bool settles = falling && s.mSnowSettles;
    mSnowSettlesCheck->setEnabled(falling);
    mSnowOnAvatarsCheck->setEnabled(falling);
    mSnowDistanceSlider->setEnabled(settles);
    mSnowFootprintsCheck->setEnabled(settles);
    mSnowFootprintsReachSlider->setEnabled(settles && s.mSnowFootprints);
    mSnowDeepCheck->setEnabled(settles);
    mSnowDeepReachSlider->setEnabled(settles && s.mSnowDeep);
    mMeltsCheck->setEnabled(editable);
    const bool thunderCard = falling && !mSnowing;
    mThunderCheck->setEnabled(thunderCard);
    mThunderFrequencySlider->setEnabled(thunderCard && s.mThunder);
    mFillSnowBtn->setEnabled(settles && s.mEnabled);
    mAuroraCheck->setEnabled(editable);
    const bool aurora = editable && s.mAurora;
    mAuroraIntensitySlider->setEnabled(aurora);
    mAuroraDial->setEnabled(aurora);
    mAuroraHeightSlider->setEnabled(aurora);
    mAuroraColoursCombo->setEnabled(aurora);
    mFogCheck->setEnabled(editable && s.mEnabled);
    const bool fog = editable && s.mEnabled && s.mFogOn;
    for (LLUICtrl* ctrl : { static_cast<LLUICtrl*>(mFogTierCombo), static_cast<LLUICtrl*>(mFogDensitySlider),
                            static_cast<LLUICtrl*>(mFogHeightSlider), static_cast<LLUICtrl*>(mFogDriftSlider),
                            static_cast<LLUICtrl*>(mFogGlowSlider), static_cast<LLUICtrl*>(mFogFromSkyCheck),
                            static_cast<LLUICtrl*>(mFogFollowSkyCheck), static_cast<LLUICtrl*>(mFogFollowsFallCheck) })
    {
        ctrl->setEnabled(fog);
    }
    mFogColourSwatch->setEnabled(fog && !s.mFogFollowSky);
    mDebrisCheck->setEnabled(editable && s.mEnabled);
    const bool debris = editable && s.mEnabled && s.mDebrisOn;
    mDebrisKindCombo->setEnabled(debris);
    mDebrisDensitySlider->setEnabled(debris);
    mDebrisStreamCheck->setEnabled(debris && s.mDebrisKind == IDDebrisKind::Leaves);
    mTumbleweedsCheck->setEnabled(editable && s.mEnabled);
}

void IDFloaterWeather::layoutGround()
{
    const S32 height = mSnowing ? mPanelHeight : mPanelHeight - SNOW_ROWS_H;
    if (mWeatherPanel->getRect().getHeight() != height)
    {
        mWeatherPanel->reshape(mWeatherPanel->getRect().getWidth(), height);
    }
    const S32 shift = mSnowing ? 0 : SNOW_ROWS_H;
    for (const WindRow& row : mWindRows)
    {
        const LLRect& rect = row.mView->getRect();
        row.mView->translate(0, height - (row.mTopOffset - shift) - rect.getHeight() - rect.mBottom);
    }
}

void IDFloaterWeather::updateSummary()
{
    const IDWeatherSettings& s = IDWeather::instance().inEffect();
    std::string word;
    if (!s.mEnabled)
    {
        word = getString("now_off");
    }
    else
    {
        const bool snow = s.mPrecipitation == IDPrecipitation::Snow;
        const F32 amount = s.mPrecipitationOn ? s.mAmount : 0.f;
        word = amount > 0.f ? amountWord(snow, amount) : getString("now_clear");
    }
    mSummaryText->setText(word);
}

std::string IDFloaterWeather::compassPoint(F32 degrees) const
{
    const F32 wrapped = std::fmod(std::fmod(degrees, 360.f) + 360.f, 360.f);
    const size_t i = static_cast<size_t>((wrapped + 22.5f) / 45.f) % 8;
    return getString(COMPASS_STRINGS[i]);
}

std::string IDFloaterWeather::amountWord(bool snow, F32 amount) const
{
    const S32 step = amount < 0.2f ? 1 : amount < 0.45f ? 2 : amount < 0.75f ? 3 : 4;
    static const char* const RAIN[] = { "now_drizzle", "now_light_rain", "now_rain", "now_downpour" };
    static const char* const SNOW[] = { "now_flurries", "now_light_snow", "now_snow", "now_blizzard" };
    return getString((snow ? SNOW : RAIN)[step - 1]);
}

std::string IDFloaterWeather::flakeWord(F32 size) const
{
    return getString(size < 0.33f ? "flake_fine" : size < 0.67f ? "flake_medium" : "flake_big");
}

std::string IDFloaterWeather::thunderWord(F32 level) const
{
    return getString(level < 0.25f ? "thunder_seldom" : level < 0.7f ? "thunder_pace" : "thunder_often");
}

std::string IDFloaterWeather::fogWord(F32 level) const
{
    return getString(level < 0.2f ? "fog_mist" : level < 0.5f ? "fog_light" : level < 0.8f ? "fog_thick" : "fog_soup");
}

std::string IDFloaterWeather::windWord(F32 level) const
{
    const char* name = level < 0.08f ? "wind_calm"
                     : level < 0.3f  ? "wind_breeze"
                     : level < 0.55f ? "wind_steady"
                     : level < 0.8f  ? "wind_strong"
                                     : "wind_gale";
    return getString(name);
}

void IDFloaterWeather::refreshSaved()
{
    mSavedPanel->deleteAllChildren();

    const std::vector<std::string> names = IDWeatherPresets::list();
    const LLRect scroll_rect = mSavedScroll->getRect();
    const S32 width = std::max(scroll_rect.getWidth() - SAVED_SCROLLBAR_W, SAVED_DELETE_W * 2);
    const S32 height = std::max(static_cast<S32>(names.size()) * SAVED_ROW_H, scroll_rect.getHeight());
    mSavedPanel->reshape(width, height);

    LLHandle<IDFloaterWeather> handle = getDerivedHandle<IDFloaterWeather>();
    S32 top = height;
    for (const std::string& name : names)
    {
        LLButton::Params pick;
        pick.name("saved_" + name);
        pick.label(name);
        pick.rect(LLRect(0, top, width - SAVED_DELETE_W - 4, top - (SAVED_ROW_H - 2)));
        pick.follows.flags(FOLLOWS_LEFT | FOLLOWS_TOP);
        pick.click_callback.function([handle, name](LLUICtrl*, const LLSD&)
        {
            if (IDFloaterWeather* self = handle.get())
            {
                self->onSavedPicked(name);
            }
        });
        if (LLButton* pick_btn = LLUICtrlFactory::create<LLButton>(pick))
        {
            mSavedPanel->addChild(pick_btn);
        }

        LLButton::Params del;
        del.name("delete_" + name);
        del.label(getString("delete_label"));
        del.rect(LLRect(width - SAVED_DELETE_W, top, width, top - (SAVED_ROW_H - 2)));
        del.follows.flags(FOLLOWS_RIGHT | FOLLOWS_TOP);
        del.click_callback.function([handle, name](LLUICtrl*, const LLSD&)
        {
            if (IDFloaterWeather* self = handle.get())
            {
                self->onSavedDeleted(name);
            }
        });
        if (LLButton* del_btn = LLUICtrlFactory::create<LLButton>(del))
        {
            mSavedPanel->addChild(del_btn);
        }
        top -= SAVED_ROW_H;
    }
    mSavedScroll->goToTop();
    updateEnabled();
}

void IDFloaterWeather::showFailure(const std::string& reason_string)
{
    LLSD args;
    args["REASON"] = getString(reason_string);
    LLNotificationsUtil::add("IDWeatherPresetFailed", args);
}

void IDFloaterWeather::onBuiltIn(IDWeatherPreset preset)
{
    edit([preset](IDWeatherSettings& s) { idWeatherApplyPreset(s, preset); });
}

void IDFloaterWeather::onSavedPicked(const std::string& name)
{
    IDWeather& weather = IDWeather::instance();
    if (!weather.editable())
    {
        return;
    }
    IDWeatherSettings s = weather.settings();
    if (!IDWeatherPresets::load(name, s))
    {
        showFailure("load_failed");
        refreshSaved();
        return;
    }
    weather.setSettings(s);
}

void IDFloaterWeather::onSavedDeleted(const std::string& name)
{
    if (!IDWeather::instance().editable())
    {
        return;
    }
    if (!IDWeatherPresets::remove(name))
    {
        showFailure("delete_failed");
    }
    LLHandle<IDFloaterWeather> handle = getDerivedHandle<IDFloaterWeather>();
    doOnIdleOneTime([handle]()
    {
        if (IDFloaterWeather* self = handle.get())
        {
            self->refreshSaved();
        }
    });
}

void IDFloaterWeather::onSave()
{
    if (!IDWeather::instance().editable())
    {
        return;
    }
    std::string name = mNameEditor->getText();
    LLStringUtil::trim(name);
    if (name.empty())
    {
        return;
    }
    if (!IDWeatherPresets::save(name, IDWeather::instance().settings()))
    {
        showFailure("save_failed");
        return;
    }
    mNameEditor->clear();
    refreshSaved();
}

void IDFloaterWeather::onLullsChanged()
{
    const F32 v = llclamp(mLullsSlider->getValueF32(), 0.f, 1.f);
    edit([v](IDWeatherSettings& s)
    {
        s.mWindMin = v;
        s.mWindMax = std::max(s.mWindMax, v);
    });
}

void IDFloaterWeather::onGustsChanged()
{
    const F32 v = llclamp(mGustsSlider->getValueF32(), 0.f, 1.f);
    edit([v](IDWeatherSettings& s)
    {
        s.mWindMax = v;
        s.mWindMin = std::min(s.mWindMin, v);
    });
}

void IDFloaterWeather::editFloat(F32 v, F32 IDWeatherSettings::* field)
{
    edit([v, field](IDWeatherSettings& s) { s.*field = v; });
}

void IDFloaterWeather::onFogColourChanged()
{
    const LLColor4& c = mFogColourSwatch->get();
    const LLColor3 colour(c.mV[VRED], c.mV[VGREEN], c.mV[VBLUE]);
    edit([colour](IDWeatherSettings& s) { s.mFogColour = colour; });
}

void IDFloaterWeather::onTintChanged()
{
    const LLColor4& c = mTintSwatch->get();
    const LLColor3 tint(c.mV[VRED], c.mV[VGREEN], c.mV[VBLUE]);
    const bool snow = mSnowing;
    edit([tint, snow](IDWeatherSettings& s) { (snow ? s.mSnowTint : s.mRainTint) = tint; });
}
