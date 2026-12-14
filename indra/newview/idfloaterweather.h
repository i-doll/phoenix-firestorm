/**
 * @file idfloaterweather.h
 * @brief <ID> Weather window.
 *
 * Part of Five's custom Firestorm fork.
 */

#ifndef ID_FLOATER_WEATHER_H
#define ID_FLOATER_WEATHER_H

#include "llfloater.h"

#include "idweather.h"

#include <functional>
#include <string>
#include <vector>

class IDCloudCompassDial;
class LLButton;
class LLColorSwatchCtrl;
class LLCheckBoxCtrl;
class LLComboBox;
class LLLineEditor;
class LLPanel;
class LLScrollContainer;
class LLSliderCtrl;
class LLTextBox;

class IDFloaterWeather : public LLFloater
{
public:
    IDFloaterWeather(const LLSD& key);
    bool postBuild() override;
    void onOpen(const LLSD& key) override;
    void draw() override;

private:
    ~IDFloaterWeather() override = default;

    void edit(const std::function<void(IDWeatherSettings&)>& change);
    void refreshFromState();
    void refreshSaved();
    void updateEnabled();
    void updateSummary();
    void layoutGround();
    void showFailure(const std::string& reason_string);

    void onBuiltIn(IDWeatherPreset preset);
    void onSavedPicked(const std::string& name);
    void onSavedDeleted(const std::string& name);
    void onSave();
    void onLullsChanged();
    void onGustsChanged();
    void onTintChanged();
    void onFogColourChanged();
    void editFloat(F32 v, F32 IDWeatherSettings::* field);

    std::string compassPoint(F32 degrees) const;
    std::string windWord(F32 level) const;
    std::string amountWord(bool snow, F32 amount) const;
    std::string flakeWord(F32 size) const;
    std::string thunderWord(F32 level) const;
    std::string fogWord(F32 level) const;

    LLTextBox*          mSummaryText = nullptr;
    LLCheckBoxCtrl*     mEnabledCheck = nullptr;
    LLTextBox*          mReasonText = nullptr;
    LLScrollContainer*  mSavedScroll = nullptr;
    LLPanel*            mSavedPanel = nullptr;
    LLLineEditor*       mNameEditor = nullptr;
    LLButton*           mSaveBtn = nullptr;
    LLCheckBoxCtrl*     mWindCheck = nullptr;
    LLCheckBoxCtrl*     mFollowCheck = nullptr;
    IDCloudCompassDial* mWindDial = nullptr;
    LLTextBox*          mWindSummary = nullptr;
    LLSliderCtrl*       mLullsSlider = nullptr;
    LLTextBox*          mLullsWord = nullptr;
    LLSliderCtrl*       mGustsSlider = nullptr;
    LLTextBox*          mGustsWord = nullptr;
    LLSliderCtrl*       mFromSlider = nullptr;
    LLComboBox*         mQualityCombo = nullptr;
    LLCheckBoxCtrl*     mShelterCheck = nullptr;
    LLCheckBoxCtrl*     mFallingCheck = nullptr;
    LLComboBox*         mPrecipitationCombo = nullptr;
    LLSliderCtrl*       mAmountSlider = nullptr;
    LLTextBox*          mAmountWord = nullptr;
    LLSliderCtrl*       mSnowSizeSlider = nullptr;
    LLTextBox*          mSnowSizeWord = nullptr;
    LLTextBox*          mTintLabel = nullptr;
    LLColorSwatchCtrl*  mTintSwatch = nullptr;
    LLSliderCtrl*       mOpacitySlider = nullptr;
    LLTextBox*          mOpacityWord = nullptr;
    LLSliderCtrl*       mThicknessSlider = nullptr;
    LLTextBox*          mThicknessWord = nullptr;
    LLSliderCtrl*       mFallSpeedSlider = nullptr;
    LLTextBox*          mFallSpeedWord = nullptr;
    LLSliderCtrl*       mFlutterSlider = nullptr;
    LLTextBox*          mFlutterWord = nullptr;
    LLCheckBoxCtrl*     mPuddlesCheck = nullptr;
    LLSliderCtrl*       mPuddleDistanceSlider = nullptr;
    LLTextBox*          mPuddleDistanceWord = nullptr;
    LLCheckBoxCtrl*     mIceCheck = nullptr;
    LLButton*           mCleanUpBtn = nullptr;
    LLCheckBoxCtrl*     mSnowSettlesCheck = nullptr;
    LLCheckBoxCtrl*     mSnowOnAvatarsCheck = nullptr;
    LLSliderCtrl*       mSnowDistanceSlider = nullptr;
    LLTextBox*          mSnowDistanceWord = nullptr;
    LLCheckBoxCtrl*     mSnowFootprintsCheck = nullptr;
    LLSliderCtrl*       mSnowFootprintsReachSlider = nullptr;
    LLTextBox*          mSnowFootprintsReachWord = nullptr;
    LLCheckBoxCtrl*     mSnowDeepCheck = nullptr;
    LLSliderCtrl*       mSnowDeepReachSlider = nullptr;
    LLTextBox*          mSnowDeepReachWord = nullptr;
    LLCheckBoxCtrl*     mMeltsCheck = nullptr;
    LLButton*           mFillSnowBtn = nullptr;
    LLCheckBoxCtrl*     mThunderCheck = nullptr;
    LLSliderCtrl*       mThunderFrequencySlider = nullptr;
    LLTextBox*          mThunderFrequencyWord = nullptr;
    LLTextBox*          mThunderSnowNote = nullptr;
    LLCheckBoxCtrl*     mAuroraCheck = nullptr;
    LLSliderCtrl*       mAuroraIntensitySlider = nullptr;
    LLTextBox*          mAuroraIntensityWord = nullptr;
    IDCloudCompassDial* mAuroraDial = nullptr;
    LLTextBox*          mAuroraDirectionWord = nullptr;
    LLSliderCtrl*       mAuroraHeightSlider = nullptr;
    LLTextBox*          mAuroraHeightWord = nullptr;
    LLComboBox*         mAuroraColoursCombo = nullptr;
    LLCheckBoxCtrl*     mFogCheck = nullptr;
    LLComboBox*         mFogTierCombo = nullptr;
    LLSliderCtrl*       mFogDensitySlider = nullptr;
    LLTextBox*          mFogDensityWord = nullptr;
    LLSliderCtrl*       mFogHeightSlider = nullptr;
    LLTextBox*          mFogHeightWord = nullptr;
    LLSliderCtrl*       mFogDriftSlider = nullptr;
    LLTextBox*          mFogDriftWord = nullptr;
    LLSliderCtrl*       mFogGlowSlider = nullptr;
    LLTextBox*          mFogGlowWord = nullptr;
    LLCheckBoxCtrl*     mFogFromSkyCheck = nullptr;
    LLCheckBoxCtrl*     mFogFollowSkyCheck = nullptr;
    LLColorSwatchCtrl*  mFogColourSwatch = nullptr;
    LLCheckBoxCtrl*     mFogFollowsFallCheck = nullptr;
    LLCheckBoxCtrl*     mDebrisCheck = nullptr;
    LLComboBox*         mDebrisKindCombo = nullptr;
    LLSliderCtrl*       mDebrisDensitySlider = nullptr;
    LLTextBox*          mDebrisDensityWord = nullptr;
    LLCheckBoxCtrl*     mDebrisStreamCheck = nullptr;
    LLCheckBoxCtrl*     mTumbleweedsCheck = nullptr;
    LLPanel*            mWeatherPanel = nullptr;

    struct WindRow
    {
        LLView* mView;
        S32     mTopOffset;
    };
    std::vector<WindRow> mWindRows;
    S32  mPanelHeight = 0;

    int  mEditable = -1;
    bool mWindOn = false;
    bool mFollowRegion = true;
    bool mFalling = false;
    bool mSnowing = false;
    boost::signals2::scoped_connection mStateConnection;
};

#endif // ID_FLOATER_WEATHER_H
