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

class IDCloudCompassDial;
class LLButton;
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
    void showFailure(const std::string& reason_string);

    void onBuiltIn(IDWeatherPreset preset);
    void onSavedPicked(const std::string& name);
    void onSavedDeleted(const std::string& name);
    void onSave();
    void onLullsChanged();
    void onGustsChanged();

    std::string compassPoint(F32 degrees) const;
    std::string windWord(F32 level) const;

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

    int  mEditable = -1;
    bool mWindOn = false;
    bool mFollowRegion = true;
    boost::signals2::scoped_connection mStateConnection;
};

#endif // ID_FLOATER_WEATHER_H
