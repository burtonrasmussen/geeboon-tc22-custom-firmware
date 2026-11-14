/**
 * @file pid.c
 * @brief Decompiled PID controller and thermocouple step logic (v1.28).
 *
 * Addresses:
 *   - 0x0802E966: PID_Compute
 *   - 0x0802EF42: PID_UpdateFromPreset
 *   - 0x0802EF9C: PID_SetDt
 *   - 0x0802ADBE: Thermocouple_And_PID_Step
 *   - 0x0802B1A2: Graph_GetTempSample
 *   - 0x0802B1C2: Graph_GetDutySample
 */

#include "tc22_hw.h"
#include <math.h>

/* External helpers not yet decompiled */
extern uint16_t Thermocouple_ReadFiltered(void); /* 0x08031B1E / ADC path */
extern void     Heater_SetPWM(uint16_t duty);    /* 0x0802E660 */

/**
 * @brief Core discrete PID step (auto-generated Embedded Coder / Simulink style).
 * Address: 0x0802E966
 */
void PID_Compute(void)
{
    tc22_pid_ctrl_t *p = (tc22_pid_ctrl_t *)&g_pid;
    p->dbg_14c = p->raw_temp;

    float filt;
    if (p->mode_b4 >= 1) {
        filt = (p->num_b8 / (float)p->mode_b4) + p->gain_74;
    } else {
        filt = p->raw_temp;
    }
    p->filt_18 = filt;
    p->flag_0c = 0;
    p->flag_0a = 0;
    p->pad_a4 = 0;
    p->pad_7c = 0;

    float err_raw = p->setpoint - filt;
    p->dbg_120 = err_raw;
    p->dbg_138 = p->setpoint - p->prev_setpoint;

    /* Deadband shaping around +-deadband_30 */
    float db = p->deadband_30;
    float err_db = 0.0f;
    if (err_raw < -db) {
        err_db = err_raw + db;
    } else if (db < err_raw) {
        err_db = err_raw - db;
    }
    p->dbg_120 = err_db;
    p->err_48 = err_db;

    float d_alpha = p->kd / p->d_filt_tau;
    p->dbg_140 = d_alpha;

    float p_term = err_db * p->kp;
    p->p_term = p_term;

    float i_state = p->i_state;
    uint8_t hold = p->hold_flag;

    if (p->ki != 0.0f && hold == 0) {
        if ((p->reset_req | p->clamped_prev) == 0) {
            float dt_over_ki = p->dt / p->ki;
            double d_in = ((double)(p->prev_p_term + p_term) * (double)dt_over_ki) * 0.5 + (double)p->d_filt_state;
            float d_in_f = (float)d_in;

            if (d_in_f > 0.0f) {
                if ((p->sat_hi_prev | p->err_sign_pos) != 0) {
                    d_in_f = 0.0f;
                }
            } else if (d_in_f < 0.0f) {
                if ((p->sat_lo_prev | p->err_sign_neg) != 0) {
                    d_in_f = 0.0f;
                }
            }
            p->dbg_120 = d_in_f;
            float prev_i = p->prev_i_state;
            float new_i = prev_i + d_in_f;
            p->d_filt_state = (prev_i - new_i) + d_in_f;
            i_state = new_i;
        }
    } else {
        p->d_filt_state = 0.0f;
        i_state = (hold != 0) ? p->init_i_34 : 0.0f;
    }

    p->i_state = i_state;

    float d_term;
    if (p->kd != 0.0f && (p->reset_req | p->clamped_prev) == 0) {
        float dt = p->dt;
        double denom = (double)d_alpha + ((double)dt * 0.5);
        float d_coef = (float)((double)p->kd / denom);
        p->dbg_128 = d_coef;

        float prev_p90 = p->prev_p_90;
        p->dbg_130 = prev_p90;

        float term1 = (p_term - prev_p90) * d_coef;
        float term2 = (dt / p->kd) * term1;
        float d_sum = term2 + p->prev_err_8c;
        p->dbg_12c = d_sum;

        float next_p90 = d_sum + prev_p90;
        d_term = term1;
        p->prev_err_8c = (prev_p90 - next_p90) + d_sum;
        p->prev_p_90 = next_p90;
    } else {
        d_term = 0.0f;
        p->prev_err_8c = 0.0f;
        p->prev_p_90 = p_term;
    }

    p->d_term = d_term;
    p->dbg_144 = 0.0f;

    uint8_t rst = p->reset_req;
    float max_out = p->max_out;
    float raw_sum;

    if (rst != 0) {
        raw_sum = p->sat_output;
    } else {
        raw_sum = (i_state + p_term) + p->bias_14;
        p->dbg_134 = raw_sum;
        if (raw_sum >= max_out) {
            p->sat_output = max_out;
        } else if (raw_sum < 0.0f) {
            p->sat_output = 0.0f;
        } else {
            p->sat_output = raw_sum;
        }
    }

    float pid_raw = p->d_term + raw_sum;
    p->dbg_134 = pid_raw;

    uint8_t clamped = 0;
    float u_cand;

    if (p->ki != 0.0f && hold == 0) {
        float ramp = p->ramp_5c;
        if (ramp >= 1.0f) {
            ramp = 1.0f;
        } else if (ramp < 0.0f) {
            ramp = 0.0f;
        }
        p->ramp_5c = ramp;

        float one_minus_ramp = (ramp <= 0.5f) ? ramp : (1.0f - ramp);
        p->dbg_13c = one_minus_ramp;

        float kp_d = p->dbg_138 * p->kp;
        float blend = (float)((((double)ramp - 1.0) - (double)one_minus_ramp) * (double)kp_d);
        p->dbg_144 = blend;

        float num = (((one_minus_ramp * kp_d) + p->antiwindup_b0) * one_minus_ramp) * p->ki;
        float den = (p->ki * one_minus_ramp) + p->dt;
        float ki_term = num / den;
        p->antiwindup_b0 = ki_term;

        u_cand = (pid_raw + blend) + ki_term;

        if (p->band_mode != 0 && rst == 0) {
            float band_hi = (float)((double)p->pid_band * 0.8);
            p->dbg_13c = band_hi;
            float err_signed = (p->kp < 0.0f) ? -p->err_48 : p->err_48;
            p->dbg_124 = err_signed;
            if ((err_signed >= p->pid_band) || (err_signed >= band_hi && p->clamped_prev != 0)) {
                clamped = 1;
                p->dbg_134 = max_out;
            } else if ((err_signed <= -p->pid_band) || (err_signed <= -band_hi && p->clamped_prev != 0)) {
                clamped = 1;
                p->dbg_134 = 0.0f;
            }
        }

        if (!clamped) {
            p->dbg_134 = u_cand;
            if (max_out < p->prev_max_out && max_out < u_cand) {
                float lim = (p->prev_max_out < u_cand) ? p->prev_max_out : u_cand;
                p->dbg_148 = lim;
                p->dbg_144 = (blend - lim) + max_out;
            } else if (p->prev_min_out < 0.0f && u_cand < 0.0f) {
                float lim = (u_cand < p->prev_min_out) ? p->prev_min_out : u_cand;
                p->dbg_148 = lim;
                p->dbg_144 = blend - lim;
            }
        }
    } else {
        p->antiwindup_b0 = 0.0f;
        u_cand = pid_raw;
    }

    p->clamped_curr = clamped;
    p->prev_max_out = max_out;
    p->prev_min_out = 0.0f;
    p->clamped_prev = clamped;

    float u_sat;
    float dbg134 = p->dbg_134;
    if (dbg134 > max_out) {
        p->err_sign_pos = 1;
        p->err_sign_neg = 0;
        p->sat_err_94 = max_out;
        u_sat = max_out;
    } else {
        p->err_sign_pos = 0;
        if (dbg134 <= 0.0f) {
            p->err_sign_neg = 1;
            p->sat_err_94 = 0.0f;
            u_sat = 0.0f;
        } else {
            p->err_sign_neg = 0;
            p->sat_err_94 = dbg134;
            u_sat = dbg134;
        }
    }

    if (p->ki != 0.0f) {
        if ((clamped | rst) != 0) {
            p->antiwindup_b0 = 0.0f;
            p->d_filt_state = 0.0f;
            i_state = (u_sat - p_term) - p->bias_14;
            if (clamped != 0) {
                p->sat_output = u_sat;
            }
        } else {
            float i_next = p->dbg_144 + i_state;
            float bias = p->bias_14;
            if (max_out < bias && max_out < u_cand && max_out < (u_cand - p->d_term)) {
                float u_exc = u_cand - max_out;
                float b_adj = i_next + (bias - max_out);
                float adj = (u_exc < b_adj) ? u_exc : b_adj;
                p->dbg_148 = adj;
                p->dbg_13c = u_exc;
                i_state = i_next - adj;
            } else if (i_next < -bias && u_cand < 0.0f && (u_cand - p->d_term) < 0.0f) {
                float b_adj = i_next + bias;
                float adj = (b_adj < u_cand) ? u_cand : b_adj;
                p->dbg_148 = adj;
                p->dbg_13c = u_cand;
                i_state = i_next - adj;
            } else {
                i_state = i_next;
            }
        }
    }

    p->i_state = i_state;
    p->prev_p_term = p_term;
    p->prev_i_state = i_state;
    p->prev_setpoint = p->setpoint;

    float out = (u_sat * p->scale_3c) + p->scale_40;
    p->output = out;

    float q = (float)((double)out * 264.8);
    if (q > 32511.0f) q = 32511.0f;
    else if (q < -32768.0f) q = -32768.0f;
    p->dbg_134 = q;
    p->output_q = (int32_t)q;

    p->diag_a0 = (u_sat >= 0.0f) ? (float)((double)(p->bias_44 * u_sat) * 0.01) : 0.0f;
}

/**
 * @brief Load active tip preset PID gains & frequency, run PID_Compute, return 0..1000 duty.
 * Address: 0x0802EF42
 */
uint16_t PID_UpdateFromPreset(float setpoint, float raw_temp)
{
    tc22_pid_ctrl_t *p = (tc22_pid_ctrl_t *)&g_pid;
    const volatile tc22_preset_cfg_t *cfg = *(&g_preset_cfg);

    p->setpoint = setpoint;
    p->raw_temp = raw_temp;
    p->reset_req = 0;

    p->dt       = 1.0f / (float)cfg->pid_freq_hz;
    p->pid_band = (float)cfg->pid_band;
    p->kp       = cfg->pid_p;
    p->ki       = cfg->pid_i;
    p->kd       = cfg->pid_d;
    p->max_out  = 1000.0f;

    PID_Compute();

    float out = p->output;
    if (isnan(out)) {
        return 0;
    }
    return (uint16_t)(int32_t)out;
}

/**
 * @brief Override PID sample period dt directly.
 * Address: 0x0802EF9C
 */
void PID_SetDt(float dt)
{
    g_pid.dt = dt;
}

/**
 * @brief Read rolling temperature sample from 280-entry graph ring buffer.
 * Address: 0x0802B1A2
 */
float Graph_GetTempSample(int16_t age)
{
    int16_t idx = (int16_t)(g_master.ring_idx - age);
    if (idx < 0) {
        idx = (int16_t)(idx + (int16_t)GRAPH_SAMPLE_COUNT);
    }
    return g_master.temp_ring[idx];
}

/**
 * @brief Read rolling PWM duty sample from 280-entry graph ring buffer.
 * Address: 0x0802B1C2
 */
uint16_t Graph_GetDutySample(int16_t age)
{
    int16_t idx = (int16_t)(g_master.ring_idx - age);
    if (idx < 0) {
        idx = (int16_t)(idx + (int16_t)GRAPH_SAMPLE_COUNT);
    }
    return g_master.duty_ring[idx];
}
