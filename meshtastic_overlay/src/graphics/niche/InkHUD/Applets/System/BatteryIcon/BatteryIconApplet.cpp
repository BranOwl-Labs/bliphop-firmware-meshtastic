#ifdef MESHTASTIC_INCLUDE_INKHUD

#include "./BatteryIconApplet.h"

using namespace NicheGraphics;

InkHUD::BatteryIconApplet::BatteryIconApplet()
{
    alwaysRender = true; // render every time the screen is updated

    // Show at boot, if user has previously enabled the feature
    if (settings->optionalFeatures.batteryIcon)
        bringToForeground();

    // Register to our have BatteryIconApplet::onPowerStatusUpdate method called when new power info is available
    // This happens whether or not the battery icon feature is enabled
    powerStatusObserver.observe(&powerStatus->onNewStatus);
}

// We handle power status' even when the feature is disabled,
// so that we have up to date data ready if the feature is enabled later.
// Otherwise could be 30s before new status update, with weird battery value displayed
int InkHUD::BatteryIconApplet::onPowerStatusUpdate(const meshtastic::Status *status)
{
    // System applets are always active
    assert(isActive());

    // This method should only receive power statuses
    // If we get a different type of status, something has gone weird elsewhere
    assert(status->getStatusType() == STATUS_TYPE_POWER);

    const meshtastic::PowerStatus *pwrStatus = (const meshtastic::PowerStatus *)status;
    const int16_t rawSoc = (int16_t)pwrStatus->getBatteryChargePercent();
    const bool chargingNow = pwrStatus->getIsCharging();

    // Round to nearest 10% with +/-2% hysteresis (requires >=7% drift from displayed bucket)
    // so ADC noise bouncing 44% <-> 45% does not trigger repeated e-ink refreshes.
    uint8_t newSocRounded = this->socRounded;
    const int16_t delta = rawSoc - (int16_t)this->socRounded;
    if (!this->socInitialized || delta >= 7 || delta <= -7) {
        newSocRounded = (uint8_t)(((rawSoc + 5) / 10) * 10);
        if (newSocRounded > 100u) newSocRounded = 100u;
    }

    const bool changed = (!this->socInitialized) || (this->socRounded != newSocRounded) || (this->isCharging != chargingNow);

    // Store updated values first, then request display refresh if enabled
    this->socInitialized = true;
    this->socRounded = newSocRounded;
    this->isCharging = chargingNow;

    if (changed && settings->optionalFeatures.batteryIcon)
        requestUpdate();

    return 0; // Tell Observable to continue informing other observers
}

void InkHUD::BatteryIconApplet::onRender(bool full)
{
    // Clear the region beneath the tile, including the border
    // Most applets are drawing onto an empty frame buffer and don't need to do this
    // We do need to do this with the battery though, as it is an "overlay"
    fillRect(0, 0, width(), height(), WHITE);

    // =====================
    // Draw battery outline
    // =====================

    // Positive terminal "bump"
    constexpr uint16_t bumpW = 2;
    const int16_t &bumpL = 1;
    const uint16_t bumpH = (height() - 2) / 2;
    const int16_t bumpT = (1 + ((height() - 2) / 2)) - (bumpH / 2);
    fillRect(bumpL, bumpT, bumpW, bumpH, BLACK);

    // Main body of battery
    const int16_t bodyL = 1 + bumpW;
    const int16_t &bodyT = 1;
    const int16_t &bodyH = height() - 2;         // Handle top/bottom padding
    const int16_t bodyW = (width() - 1) - bumpW; // Handle 1px left pad
    drawRect(bodyL, bodyT, bodyW, bodyH, BLACK);

    // Erase join between bump and body
    drawLine(bodyL, bumpT, bodyL, bumpT + bumpH - 1, WHITE);

    // ===================
    // Draw battery level
    // ===================

    constexpr int16_t slicePad = 2;
    int16_t sliceL = bodyL + slicePad;
    const int16_t sliceT = bodyT + slicePad;
    const uint16_t sliceH = bodyH - (slicePad * 2);
    uint16_t sliceW = bodyW - (slicePad * 2);

    sliceW = (sliceW * socRounded) / 100;          // Apply percentage
    sliceL += ((bodyW - (slicePad * 2)) - sliceW); // Shift slice to the battery's negative terminal, correcting drain direction

    hatchRegion(sliceL, sliceT, sliceW, sliceH, 2, BLACK);
    drawRect(sliceL, sliceT, sliceW, sliceH, BLACK);

    // Draw crisp charging '+' badge with white halo when charging
    if (isCharging && bodyW >= 9 && bodyH >= 7) {
        const int16_t cx = bodyL + (bodyW / 2);
        const int16_t cy = bodyT + (bodyH / 2);
        fillRect(cx - 3, cy - 3, 7, 7, WHITE);
        drawLine(cx - 2, cy, cx + 2, cy, BLACK);
        drawLine(cx, cy - 2, cx, cy + 2, BLACK);
    }
}

#endif
