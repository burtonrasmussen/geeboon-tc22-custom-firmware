/**
 * @file tip_wizard.h
 * @brief v1.33 On-device Docked Tip Characterization & Model-Tuning Wizard UI.
 */
#ifndef TC22_TIP_WIZARD_H
#define TC22_TIP_WIZARD_H

#include <stdint.h>

/**
 * @brief Enter the full-screen Docked Tip Tuning Wizard.
 * @param on_exit Callback invoked when the wizard finishes or is cancelled
 *                (typically returns to the Tip Profiles menu page).
 */
void tip_wizard_enter(void (*on_exit)(void));

#endif /* TC22_TIP_WIZARD_H */
