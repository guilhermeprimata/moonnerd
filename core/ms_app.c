#include "ms/ms_app.h"
#include "ms_hal.h"
#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#define MS_BARRIER() __asm__ volatile("" ::: "memory")
#else
#define MS_BARRIER() do {} while (0)
#endif

typedef struct {
    uint32_t base;
    uint32_t slot_size;
} ms_part_t;

static const ms_part_t k_parts[MS_SLOT_COUNT] = {
    { MS_FL_WAVE_BASE, MS_FL_WAVE_SLOT },
    { MS_FL_CHIP_BASE, MS_FL_CHIP_SLOT },
    { MS_FL_TECHNO_BASE, MS_FL_TECHNO_SLOT },
    { MS_FL_AMBIENT_BASE, MS_FL_AMBIENT_SLOT }
};

static bool part_read(ms_slot_id_t s, uint32_t slot, uint32_t off, void *dst, size_t len)
{
    if (slot >= 2u || !dst || off + len > k_parts[s].slot_size) return false;
    return ms_hal_flash_read(k_parts[s].base + slot * k_parts[s].slot_size + off, dst, len);
}

static bool part_erase(ms_slot_id_t s, uint32_t slot)
{
    if (slot >= 2u) return false;
    uint32_t addr = k_parts[s].base + slot * k_parts[s].slot_size;
    for (uint32_t off = 0u; off < k_parts[s].slot_size; off += 4096u) {
        if (!ms_hal_flash_erase4k(addr + off)) return false;
    }
    return true;
}

static bool part_write(ms_slot_id_t s, uint32_t slot, uint32_t off, const void *src, size_t len)
{
    if (slot >= 2u || !src || off + len > k_parts[s].slot_size) return false;
    return ms_hal_flash_write(k_parts[s].base + slot * k_parts[s].slot_size + off, src, len);
}

#define DEFINE_SLOT_IO(NAME, SLOT_ENUM) \
    static bool NAME##_read(uint32_t slot, uint32_t off, void *dst, size_t len) \
        { return part_read((SLOT_ENUM), slot, off, dst, len); } \
    static bool NAME##_erase(uint32_t slot) \
        { return part_erase((SLOT_ENUM), slot); } \
    static bool NAME##_write(uint32_t slot, uint32_t off, const void *src, size_t len) \
        { return part_write((SLOT_ENUM), slot, off, src, len); }

DEFINE_SLOT_IO(io_wave, MS_SLOT_WAVE)
DEFINE_SLOT_IO(io_chip, MS_SLOT_CHIP)
DEFINE_SLOT_IO(io_techno, MS_SLOT_TECHNO)
DEFINE_SLOT_IO(io_ambient, MS_SLOT_AMBIENT)

static uint32_t meta_crc(const ms_meta_t *m)
{
    return mwv_crc32(m, offsetof(ms_meta_t, crc32));
}

bool ms_app_meta_load(ms_meta_t *out_meta)
{
    if (!out_meta) return false;
    ms_meta_t m;
    if (!ms_hal_flash_read(MS_FL_META_BASE, &m, sizeof(m))) return false;
    if (m.magic != MS_META_MAGIC || m.version != MS_META_VERSION) return false;
    if (m.last_instrument >= MS_SLOT_COUNT) return false;
    if (m.crc32 != meta_crc(&m)) return false;
    *out_meta = m;
    return true;
}

bool ms_app_meta_save(const ms_meta_t *meta)
{
    if (!meta) return false;
    ms_meta_t m = *meta;
    m.magic = MS_META_MAGIC;
    m.version = MS_META_VERSION;
    if (m.last_instrument >= MS_SLOT_COUNT) m.last_instrument = 0u;
    m.crc32 = meta_crc(&m);
    if (!ms_hal_flash_erase4k(MS_FL_META_BASE)) return false;
    return ms_hal_flash_write(MS_FL_META_BASE, &m, sizeof(m));
}

static uint32_t active_dirty_token(const ms_app_t *app)
{
    switch (app->active_slot) {
    case MS_SLOT_WAVE: return app->eng.wave.dirty_gen;
    case MS_SLOT_CHIP: return app->eng.chip.dirty_gen;
    case MS_SLOT_TECHNO: return app->eng.techno.dirty_gen;
    case MS_SLOT_AMBIENT: return app->eng.ambient.dirty_gen;
    default: return 0u;
    }
}

static bool active_is_playing(const ms_app_t *app)
{
    switch (app->active_slot) {
    case MS_SLOT_WAVE: return app->eng.wave.seq.playing;
    case MS_SLOT_CHIP: return app->eng.chip.seq.playing;
    case MS_SLOT_TECHNO: return app->eng.techno.seq.playing;
    case MS_SLOT_AMBIENT: return app->eng.ambient.seq.playing;
    default: return false;
    }
}

static bool active_manual_save_req(ms_app_t *app)
{
    switch (app->active_slot) {
    case MS_SLOT_WAVE: return app->ui.wave.manual_save_req;
    case MS_SLOT_CHIP: return app->ui.chip.manual_save_req;
    case MS_SLOT_TECHNO: return app->ui.techno.manual_save_req;
    case MS_SLOT_AMBIENT: return app->ui.ambient.manual_save_req;
    default: return false;
    }
}

static void clear_manual_save_req(ms_app_t *app)
{
    switch (app->active_slot) {
    case MS_SLOT_WAVE: app->ui.wave.manual_save_req = false; app->ui.wave.needs_full_redraw = true; break;
    case MS_SLOT_CHIP: app->ui.chip.manual_save_req = false; app->ui.chip.needs_full_redraw = true; break;
    case MS_SLOT_TECHNO: app->ui.techno.manual_save_req = false; app->ui.techno.needs_full_redraw = true; break;
    case MS_SLOT_AMBIENT: app->ui.ambient.manual_save_req = false; app->ui.ambient.needs_full_redraw = true; break;
    default: break;
    }
}

bool ms_app_save_active(ms_app_t *app)
{
    if (!app || app->mode != MS_MODE_APP) return false;
    bool ok = false;
    switch (app->active_slot) {
    case MS_SLOT_WAVE: {
        mwv_storage_io_t io = { io_wave_read, io_wave_erase, io_wave_write, 2u };
        mwv_storage_result_t r = mwv_storage_save_ex(&io, &app->eng.wave.project);
        ok = (r == MWV_STORE_OK || r == MWV_STORE_ERR_FOREIGN);
        break;
    }
    case MS_SLOT_CHIP: {
        mch_storage_io_t io = { io_chip_read, io_chip_erase, io_chip_write, 2u };
        mch_storage_result_t r = mch_storage_save_ex(&io, &app->eng.chip.project);
        ok = (r == MCH_STORE_OK || r == MCH_STORE_ERR_FOREIGN);
        break;
    }
    case MS_SLOT_TECHNO: {
        mtn_storage_io_t io = { io_techno_read, io_techno_erase, io_techno_write, 2u };
        mtn_storage_result_t r = mtn_storage_save_ex(&io, &app->eng.techno.project);
        ok = (r == MTN_STORE_OK || r == MTN_STORE_ERR_FOREIGN);
        break;
    }
    case MS_SLOT_AMBIENT: {
        mab_storage_io_t io = { io_ambient_read, io_ambient_erase, io_ambient_write, 2u };
        mab_storage_result_t r = mab_storage_save_ex(&io, &app->eng.ambient.project);
        ok = (r == MAB_STORE_OK || r == MAB_STORE_ERR_FOREIGN);
        break;
    }
    default: break;
    }
    clear_manual_save_req(app);
    if (ok) app->saved_gen = active_dirty_token(app);
    return ok;
}

void ms_app_enter_launcher(ms_app_t *app)
{
    if (!app) return;
    ms_hal_audio_set_muted(true);
    MS_BARRIER();
    if (app->mode == MS_MODE_APP && active_dirty_token(app) != app->saved_gen) {
        (void)ms_app_save_active(app);
    }
    app->mode = MS_MODE_LAUNCHER;
    app->btn_home_down = false;
    app->btn_glo_down = false;
    app->combo_hold_ms = 0u;
    ms_launcher_init(&app->launcher, app->fb, (uint8_t)app->active_slot);
}

void ms_app_launch_slot(ms_app_t *app, ms_slot_id_t slot)
{
    if (!app || slot >= MS_SLOT_COUNT) return;
    ms_hal_audio_set_muted(true);
    MS_BARRIER();
    if (app->mode == MS_MODE_APP && active_dirty_token(app) != app->saved_gen) {
        (void)ms_app_save_active(app);
    }
    app->active_slot = slot;
    if (!app->meta_valid || app->meta.last_instrument != (uint8_t)slot) {
        app->meta.last_instrument = (uint8_t)slot;
        app->meta.boot_to_launcher = 1u;
        app->meta.seq_gen++;
        app->meta_valid = ms_app_meta_save(&app->meta);
    }
    memset(&app->eng, 0, sizeof(app->eng));
    memset(&app->ui, 0, sizeof(app->ui));

    switch (slot) {
    case MS_SLOT_WAVE: {
        mwv_engine_init(&app->eng.wave, app->sample_rate);
        mwv_storage_io_t io = { io_wave_read, io_wave_erase, io_wave_write, 2u };
        if (mwv_storage_load(&io, &app->eng.wave.project, NULL)) {
            mwv_analyze_harmony(&app->eng.wave.project, &app->eng.wave.harmony);
            mwv_engine_sync_params(&app->eng.wave);
        }
        mwv_ui_init(&app->ui.wave, app->fb);
        app->ui.wave.page = MWV_PAGE_MIXER;
        app->ui.wave.needs_full_redraw = true;
        break;
    }
    case MS_SLOT_CHIP: {
        mch_engine_init(&app->eng.chip, app->sample_rate);
        mch_storage_io_t io = { io_chip_read, io_chip_erase, io_chip_write, 2u };
        if (mch_storage_load(&io, &app->eng.chip.project, NULL)) {
            mch_analyze_harmony(&app->eng.chip.project, &app->eng.chip.harmony);
            mch_engine_sync_params(&app->eng.chip);
        }
        mch_ui_init(&app->ui.chip, app->fb);
        app->ui.chip.page = MCH_PAGE_MIXER;
        app->ui.chip.needs_full_redraw = true;
        break;
    }
    case MS_SLOT_TECHNO: {
        mtn_engine_init(&app->eng.techno, app->sample_rate);
        mtn_storage_io_t io = { io_techno_read, io_techno_erase, io_techno_write, 2u };
        if (mtn_storage_load(&io, &app->eng.techno.project, NULL)) {
            mtn_analyze_harmony(&app->eng.techno.project, &app->eng.techno.harmony);
            mtn_engine_sync_params(&app->eng.techno);
        }
        mtn_ui_init(&app->ui.techno, app->fb);
        app->ui.techno.page = MTN_PAGE_MIXER;
        app->ui.techno.needs_full_redraw = true;
        break;
    }
    case MS_SLOT_AMBIENT: {
        mab_engine_init(&app->eng.ambient, app->sample_rate);
        mab_storage_io_t io = { io_ambient_read, io_ambient_erase, io_ambient_write, 2u };
        if (mab_storage_load(&io, &app->eng.ambient.project, NULL)) {
            mab_analyze_harmony(&app->eng.ambient.project, &app->eng.ambient.harmony);
            mab_engine_sync_params(&app->eng.ambient);
        }
        mab_ui_init(&app->ui.ambient, app->fb);
        app->ui.ambient.page = MAB_PAGE_MIXER;
        app->ui.ambient.needs_full_redraw = true;
        break;
    }
    default: break;
    }

    app->saved_gen = active_dirty_token(app);
    app->last_edit_us = ms_hal_time_us();
    app->btn_home_down = false;
    app->btn_glo_down = false;
    app->combo_hold_ms = 0u;
    app->combo_fired = false;
    app->launcher.active = false;
    app->mode = MS_MODE_APP;
    MS_BARRIER();
    ms_hal_audio_set_muted(false);
}

void ms_app_init(ms_app_t *app, uint16_t *fb, uint32_t sample_rate)
{
    memset(app, 0, sizeof(*app));
    app->fb = fb;
    app->sample_rate = sample_rate;
    app->active_slot = (ms_slot_id_t)0;
    if (ms_app_meta_load(&app->meta)) {
        app->meta_valid = true;
        app->active_slot = (ms_slot_id_t)app->meta.last_instrument;
    } else {
        app->meta.magic = MS_META_MAGIC;
        app->meta.version = MS_META_VERSION;
        app->meta.last_instrument = 0u;
        app->meta.boot_to_launcher = 1u;
        app->meta.seq_gen = 1u;
        app->meta_valid = false;
    }
    ms_app_enter_launcher(app);
}

void ms_app_audio_process(ms_app_t *app, float *out_lr, uint32_t frames)
{
    if (!app || app->mode != MS_MODE_APP) {
        memset(out_lr, 0, (size_t)frames * 2u * sizeof(float));
        return;
    }
    switch (app->active_slot) {
    case MS_SLOT_WAVE: mwv_engine_process(&app->eng.wave, out_lr, frames); break;
    case MS_SLOT_CHIP: mch_engine_process(&app->eng.chip, out_lr, frames); break;
    case MS_SLOT_TECHNO: mtn_engine_process(&app->eng.techno, out_lr, frames); break;
    case MS_SLOT_AMBIENT: mab_engine_process(&app->eng.ambient, out_lr, frames); break;
    default: memset(out_lr, 0, (size_t)frames * 2u * sizeof(float)); break;
    }
}

void ms_app_service(ms_app_t *app, uint32_t dt_ms, uint32_t now_us)
{
    if (!app) return;
    if (app->mode == MS_MODE_LAUNCHER) {
        ms_launcher_service(&app->launcher, dt_ms);
        return;
    }
    if (app->btn_home_down && app->btn_glo_down && !app->combo_fired) {
        app->combo_hold_ms += dt_ms;
        if (app->combo_hold_ms >= 500u) {
            app->combo_fired = true;
            ms_app_enter_launcher(app);
            return;
        }
    }
    switch (app->active_slot) {
    case MS_SLOT_WAVE: mwv_ui_service(&app->ui.wave, &app->eng.wave, dt_ms); break;
    case MS_SLOT_CHIP: mch_ui_service(&app->ui.chip, &app->eng.chip, dt_ms); break;
    case MS_SLOT_TECHNO: mtn_ui_service(&app->ui.techno, &app->eng.techno, dt_ms); break;
    case MS_SLOT_AMBIENT: mab_ui_service(&app->ui.ambient, &app->eng.ambient, dt_ms); break;
    default: break;
    }
    uint32_t cur_gen = active_dirty_token(app);
    if (cur_gen != app->saved_gen && app->last_edit_us == 0u) app->last_edit_us = now_us;
    if (active_manual_save_req(app) ||
        (!active_is_playing(app) && cur_gen != app->saved_gen && (now_us - app->last_edit_us >= 2000000u))) {
        (void)ms_app_save_active(app);
        app->last_edit_us = now_us;
    }
}

void ms_app_on_button(ms_app_t *app, uint16_t btn_id, bool pressed)
{
    if (!app) return;
    if (btn_id == 8u) {
        app->btn_home_down = pressed;
        if (!pressed) { app->combo_hold_ms = 0u; app->combo_fired = false; }
    } else if (btn_id == 7u) {
        app->btn_glo_down = pressed;
        if (!pressed) { app->combo_hold_ms = 0u; app->combo_fired = false; }
    }
    if (app->btn_home_down && app->btn_glo_down && pressed) {
        app->combo_hold_ms = 0u;
        app->combo_fired = false;
    }
    if (app->mode == MS_MODE_LAUNCHER) {
        if (!pressed) return;
        if (btn_id == 12u || btn_id == 8u || btn_id == 1u || btn_id == 13u) {
            ms_app_launch_slot(app, (ms_slot_id_t)app->launcher.selected);
            return;
        }
        if (btn_id >= 3u && btn_id <= 6u) {
            uint8_t idx = (uint8_t)(btn_id - 3u);
            if (idx < MS_SLOT_COUNT) {
                if (app->launcher.selected == idx) ms_app_launch_slot(app, (ms_slot_id_t)idx);
                else { app->launcher.selected = idx; app->launcher.needs_redraw = true; }
            }
        }
        return;
    }
    switch (app->active_slot) {
    case MS_SLOT_WAVE: mwv_ui_on_button(&app->ui.wave, &app->eng.wave, btn_id, pressed); break;
    case MS_SLOT_CHIP: mch_ui_on_button(&app->ui.chip, &app->eng.chip, btn_id, pressed); break;
    case MS_SLOT_TECHNO: mtn_ui_on_button(&app->ui.techno, &app->eng.techno, btn_id, pressed); break;
    case MS_SLOT_AMBIENT: mab_ui_on_button(&app->ui.ambient, &app->eng.ambient, btn_id, pressed); break;
    default: break;
    }
    app->last_edit_us = ms_hal_time_us();
}

void ms_app_on_key(ms_app_t *app, uint16_t key_id, bool pressed)
{
    if (!app) return;
    if (app->mode == MS_MODE_LAUNCHER) {
        if (pressed && key_id < MS_SLOT_COUNT) ms_app_launch_slot(app, (ms_slot_id_t)key_id);
        return;
    }
    switch (app->active_slot) {
    case MS_SLOT_WAVE: mwv_ui_on_key(&app->ui.wave, &app->eng.wave, key_id, pressed); break;
    case MS_SLOT_CHIP: mch_ui_on_key(&app->ui.chip, &app->eng.chip, key_id, pressed); break;
    case MS_SLOT_TECHNO: mtn_ui_on_key(&app->ui.techno, &app->eng.techno, key_id, pressed); break;
    case MS_SLOT_AMBIENT: mab_ui_on_key(&app->ui.ambient, &app->eng.ambient, key_id, pressed); break;
    default: break;
    }
    app->last_edit_us = ms_hal_time_us();
}

void ms_app_on_encoder(ms_app_t *app, uint16_t enc_id, int16_t delta)
{
    if (!app || delta == 0) return;
    if (app->mode == MS_MODE_LAUNCHER) {
        int32_t s = (int32_t)app->launcher.selected + ((delta > 0) ? 1 : -1);
        while (s < 0) s += (int32_t)MS_SLOT_COUNT;
        app->launcher.selected = (uint8_t)(s % (int32_t)MS_SLOT_COUNT);
        app->launcher.needs_redraw = true;
        return;
    }
    switch (app->active_slot) {
    case MS_SLOT_WAVE: mwv_ui_on_encoder(&app->ui.wave, &app->eng.wave, enc_id, delta); break;
    case MS_SLOT_CHIP: mch_ui_on_encoder(&app->ui.chip, &app->eng.chip, enc_id, delta); break;
    case MS_SLOT_TECHNO: mtn_ui_on_encoder(&app->ui.techno, &app->eng.techno, enc_id, delta); break;
    case MS_SLOT_AMBIENT: mab_ui_on_encoder(&app->ui.ambient, &app->eng.ambient, enc_id, delta); break;
    default: break;
    }
    app->last_edit_us = ms_hal_time_us();
}

void ms_app_on_midi_byte(ms_app_t *app, uint8_t byte)
{
    if (!app || app->mode != MS_MODE_APP) return;
    switch (app->active_slot) {
    case MS_SLOT_WAVE: (void)mwv_engine_post_midi_byte(&app->eng.wave, byte); break;
    case MS_SLOT_CHIP: (void)mch_engine_post_midi_byte(&app->eng.chip, byte); break;
    case MS_SLOT_TECHNO: (void)mtn_engine_post_midi_byte(&app->eng.techno, byte); break;
    case MS_SLOT_AMBIENT: (void)mab_engine_post_midi_byte(&app->eng.ambient, byte); break;
    default: break;
    }
}

void ms_app_on_midi_panic(ms_app_t *app)
{
    if (!app || app->mode != MS_MODE_APP) return;
    switch (app->active_slot) {
    case MS_SLOT_WAVE: (void)mwv_engine_post_panic(&app->eng.wave); break;
    case MS_SLOT_CHIP: (void)mch_engine_post_panic(&app->eng.chip); break;
    case MS_SLOT_TECHNO: (void)mtn_engine_post_panic(&app->eng.techno); break;
    case MS_SLOT_AMBIENT: (void)mab_engine_post_panic(&app->eng.ambient); break;
    default: break;
    }
}

size_t ms_app_pop_midi_tx(ms_app_t *app, uint8_t *buf, size_t cap)
{
    if (!app || app->mode != MS_MODE_APP) return 0u;
    switch (app->active_slot) {
    case MS_SLOT_WAVE: return mwv_engine_pop_midi_tx(&app->eng.wave, buf, cap);
    case MS_SLOT_CHIP: return mch_engine_pop_midi_tx(&app->eng.chip, buf, cap);
    case MS_SLOT_TECHNO: return mtn_engine_pop_midi_tx(&app->eng.techno, buf, cap);
    case MS_SLOT_AMBIENT: return mab_engine_pop_midi_tx(&app->eng.ambient, buf, cap);
    default: return 0u;
    }
}

void ms_app_update_leds(const ms_app_t *app)
{
    if (!app) return;
    if (app->mode == MS_MODE_LAUNCHER) {
        for (uint16_t b = 0u; b < 14u; ++b) {
            uint8_t lvl = (b == 12u || b == 8u) ? 3u : 1u;
            ms_hal_led_set_level(b, lvl);
        }
        for (uint16_t k = 0u; k < 27u; ++k) {
            uint8_t lvl = (k < MS_SLOT_COUNT) ? ((k == app->launcher.selected) ? 3u : 1u) : 0u;
            ms_hal_led_set_level((uint16_t)(14u + k), lvl);
        }
        return;
    }
    switch (app->active_slot) {
    case MS_SLOT_WAVE:
        for (uint16_t b = 0u; b < 14u; ++b) ms_hal_led_set_level(b, mwv_ui_btn_led(&app->ui.wave, &app->eng.wave, b));
        for (uint16_t k = 0u; k < 27u; ++k) ms_hal_led_set_level((uint16_t)(14u + k), mwv_ui_key_led(&app->ui.wave, &app->eng.wave, k));
        break;
    case MS_SLOT_CHIP:
        for (uint16_t b = 0u; b < 14u; ++b) ms_hal_led_set_level(b, mch_ui_btn_led(&app->ui.chip, &app->eng.chip, b));
        for (uint16_t k = 0u; k < 27u; ++k) ms_hal_led_set_level((uint16_t)(14u + k), mch_ui_key_led(&app->ui.chip, &app->eng.chip, k));
        break;
    case MS_SLOT_TECHNO:
        for (uint16_t b = 0u; b < 14u; ++b) ms_hal_led_set_level(b, mtn_ui_btn_led(&app->ui.techno, &app->eng.techno, b));
        for (uint16_t k = 0u; k < 27u; ++k) ms_hal_led_set_level((uint16_t)(14u + k), mtn_ui_key_led(&app->ui.techno, &app->eng.techno, k));
        break;
    case MS_SLOT_AMBIENT:
        for (uint16_t b = 0u; b < 14u; ++b) ms_hal_led_set_level(b, mab_ui_btn_led(&app->ui.ambient, &app->eng.ambient, b));
        for (uint16_t k = 0u; k < 27u; ++k) ms_hal_led_set_level((uint16_t)(14u + k), mab_ui_key_led(&app->ui.ambient, &app->eng.ambient, k));
        break;
    default: break;
    }
}

bool ms_app_render(ms_app_t *app, uint16_t *dx0, uint16_t *dy0, uint16_t *dw, uint16_t *dh)
{
    if (!app) return false;
    if (app->mode == MS_MODE_LAUNCHER) {
        ms_launcher_render(&app->launcher, &app->meta);
        if (!app->launcher.dirty) return false;
        *dx0 = 0u; *dy0 = 0u; *dw = MS_DISP_W; *dh = MS_DISP_H;
        app->launcher.dirty = false;
        return true;
    }
    switch (app->active_slot) {
    case MS_SLOT_WAVE:
        mwv_ui_render(&app->ui.wave, &app->eng.wave);
        if (!app->ui.wave.gfx.dirty) return false;
        *dx0 = app->ui.wave.gfx.dx0; *dy0 = app->ui.wave.gfx.dy0;
        *dw = (uint16_t)(app->ui.wave.gfx.dx1 - app->ui.wave.gfx.dx0);
        *dh = (uint16_t)(app->ui.wave.gfx.dy1 - app->ui.wave.gfx.dy0);
        mwv_gfx_clear_dirty(&app->ui.wave.gfx);
        return true;
    case MS_SLOT_CHIP:
        mch_ui_render(&app->ui.chip, &app->eng.chip);
        if (!app->ui.chip.gfx.dirty) return false;
        *dx0 = app->ui.chip.gfx.dx0; *dy0 = app->ui.chip.gfx.dy0;
        *dw = (uint16_t)(app->ui.chip.gfx.dx1 - app->ui.chip.gfx.dx0);
        *dh = (uint16_t)(app->ui.chip.gfx.dy1 - app->ui.chip.gfx.dy0);
        mch_gfx_clear_dirty(&app->ui.chip.gfx);
        return true;
    case MS_SLOT_TECHNO:
        mtn_ui_render(&app->ui.techno, &app->eng.techno);
        if (!app->ui.techno.gfx.dirty) return false;
        *dx0 = app->ui.techno.gfx.dx0; *dy0 = app->ui.techno.gfx.dy0;
        *dw = (uint16_t)(app->ui.techno.gfx.dx1 - app->ui.techno.gfx.dx0);
        *dh = (uint16_t)(app->ui.techno.gfx.dy1 - app->ui.techno.gfx.dy0);
        mtn_gfx_clear_dirty(&app->ui.techno.gfx);
        return true;
    case MS_SLOT_AMBIENT:
        mab_ui_render(&app->ui.ambient, &app->eng.ambient);
        if (!app->ui.ambient.gfx.dirty) return false;
        *dx0 = app->ui.ambient.gfx.dx0; *dy0 = app->ui.ambient.gfx.dy0;
        *dw = (uint16_t)(app->ui.ambient.gfx.dx1 - app->ui.ambient.gfx.dx0);
        *dh = (uint16_t)(app->ui.ambient.gfx.dy1 - app->ui.ambient.gfx.dy0);
        mab_gfx_clear_dirty(&app->ui.ambient.gfx);
        return true;
    default: return false;
    }
}

bool ms_app_is_screensaver(const ms_app_t *app)
{
    if (!app || app->mode != MS_MODE_APP) return false;
    switch (app->active_slot) {
    case MS_SLOT_WAVE: return app->ui.wave.page == MWV_PAGE_SCREENSAVER;
    case MS_SLOT_CHIP: return app->ui.chip.page == MCH_PAGE_SCREENSAVER;
    case MS_SLOT_TECHNO: return app->ui.techno.page == MTN_PAGE_SCREENSAVER;
    case MS_SLOT_AMBIENT: return app->ui.ambient.page == MAB_PAGE_SCREENSAVER;
    default: return false;
    }
}
