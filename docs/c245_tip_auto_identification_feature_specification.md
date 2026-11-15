# Feature Specification: C245 Tip Auto-Identification

## 1. Overview
This specification outlines a custom firmware feature for C245-style soldering stations (e.g., TC-22 clones). The feature allows the station to automatically identify different user-registered C245 tips upon a cold boot without relying on digital handshakes, RFID, or physical ID pins. 

## 2. Theory of Operation
Standard C245 cartridges lack digital identification; they contain only a series-connected heater and thermocouple. However, different tip geometries (e.g., micro-conical vs. heavy chisel) possess different thermal masses ($C_{th}$). 

Because the heater/thermocouple assembly is located inside the cartridge shaft and separated from the tip's distal end by a section of thermally resistive core, we can measure the system's thermal step response. By injecting a known quantity of energy and measuring how quickly that heat diffuses from the internal heater into the surrounding copper mass ($dT/dt$), we can generate a unique "thermal fingerprint" for each tip type.

## 3. Desired Use Cases
Identifying the specific tip enables dynamic firmware adjustments, including:
*   **Per-Tip Temperature Calibration:** Adjusting offsets to account for the thermal gradient differences between short and long tips.
*   **Per-Tip PID Tuning:** Loading specific Proportional-Integral-Derivative coefficients (e.g., aggressive tuning for a heavy chisel, conservative tuning for a micro-tip to prevent overshoot).
*   **Per-Tip Default Setpoints:** Automatically setting the target temperature based on the recognized tip (e.g., 320°C for fine SMD work, 380°C for heavy ground planes).
*   **Heat-Set Insert Dynamic Behavior:** Implementing "scalding protection" when using a heat-set insert adapter. The firmware can detect the massive negative $dT/dt$ transient that occurs when a cold brass insert is screwed onto the hot adapter, triggering a "soft-recovery" ramp rather than aggressive PID integral windup.

## 4. Implementation Options for Sensing
1.  **Low-Power Heating Ramp:** Apply a constant 5-10% PWM duty cycle and measure the time it takes to reach a specific $\Delta T$. Provides high SNR but takes several seconds and risks pushing the tip beyond comfortable touch temperatures.
2.  **Natural Cooling Decay:** Heat the tip to 150°C, cut power, and map the exponential decay curve ($e^{-t/\tau}$). Highly accurate but fails the requirement to identify the tip while it is still safe to touch.
3.  **Thermal Impulse Response ("Thermal Ping"):** Inject a micro-burst of maximum power and measure the immediate thermal diffusion. **(Recommended)**

## 5. Recommended Method: Thermal Impulse Response
This method identifies the tip in under 1 second while ensuring the external tip remains safe to touch (strictly under 60°C, ideally under 40°C).

### Procedure
1.  **Cold Boot Check:** Read the initial thermocouple value ($T_0$). The sequence only proceeds if $T_0$ is near ambient room temperature.
2.  **Impulse Injection:** Drive the heater at 100% PWM for a precisely controlled duration (e.g., 50ms). This injects roughly 10-12 Joules of energy. 
    *   *Note:* The internal heater will experience a sharp temperature spike, but due to the specific heat capacity of the copper tip, the external equalization temperature will only rise by 5°C to 15°C, remaining well below the 60°C touch-safe limit.
3.  **Diffusion Measurement:** Cut power to 0% PWM. Sample the ADC at high frequency over the next 500 to 1000 milliseconds. 
4.  **Classification:** Calculate the slope of the temperature decay ($dT/dt$) as the heat bleeds from the internal heater into the tip mass. 
    *   A heavy mass tip will act as a large heat sink, causing a rapid internal temperature drop.
    *   A low mass tip will cause a slower internal temperature drop.
5.  **Matching:** Compare the calculated slope/decay profile against a user-defined calibration table saved in EEPROM to load the appropriate tip profile.

### Requirements & Considerations
*   **ADC Noise Filtering:** Because the temperature deltas are relatively small during the diffusion phase, the firmware must implement an Exponential Moving Average (EMA) or fast low-pass filter on the raw ADC micro-volt readings.
*   **User Training:** The user must initiate a "Learning Mode" on a cold tip to save the baseline thermal ping signature and assign it a profile slot/name.
*   **Solder Mass Variance:** The amount of tinned solder on the tip introduces a slight variable to the thermal mass. The matching algorithm should use a tolerance window (e.g., $\pm 5\%$) rather than an exact integer match.