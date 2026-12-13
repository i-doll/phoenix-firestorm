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
        const char* name = "now_clear";
        if (amount > 0.f)
        {
            const S32 step = amount < 0.2f ? 1 : amount < 0.45f ? 2 : amount < 0.75f ? 3 : 4;
            static const char* const RAIN[] = { "now_drizzle", "now_light_rain", "now_rain", "now_downpour" };
            static const char* const SNOW[] = { "now_flurries", "now_light_snow", "now_snow", "now_blizzard" };
            name = (snow ? SNOW : RAIN)[step - 1];
        }
        word = getString(name);
    }
    mSummaryText->setText(word);
}

std::string IDFloaterWeather::compassPoint(F32 degrees) const
{
    const F32 wrapped = std::fmod(std::fmod(degrees, 360.f) + 360.f, 360.f);
    const size_t i = static_cast<size_t>((wrapped + 22.5f) / 45.f) % 8;
    return getString(COMPASS_STRINGS[i]);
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
