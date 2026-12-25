// SPDX-License-Identifier: GPL-2.0-or-later
// One-tap top-bar button + Quick Settings tile for 4-way auto-rotation on OPD2409.
import Clutter from 'gi://Clutter';
import Gio from 'gi://Gio';
import GObject from 'gi://GObject';
import St from 'gi://St';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import * as PanelMenu from 'resource:///org/gnome/shell/ui/panelMenu.js';
import {QuickToggle, SystemIndicator} from 'resource:///org/gnome/shell/ui/quickSettings.js';

const SCHEMA = 'org.gnome.settings-daemon.peripherals.touchscreen';
const KEY = 'orientation-lock';

const OpdAutoRotateToggle = GObject.registerClass(
class OpdAutoRotateToggle extends QuickToggle {
    _init(settings) {
        super._init({
            title: '自动旋转',
            iconName: 'rotation-allowed-symbolic',
        });
        this._settings = settings;
        this._sync();
        this._sigId = this._settings.connect(`changed::${KEY}`, () => this._sync());
        this.connect('clicked', () => {
            const locked = this._settings.get_boolean(KEY);
            this._settings.set_boolean(KEY, !locked);
        });
        this.connect('destroy', () => {
            if (this._sigId) {
                this._settings.disconnect(this._sigId);
                this._sigId = 0;
            }
        });
    }

    _sync() {
        const locked = this._settings.get_boolean(KEY);
        this.checked = !locked;
        this.iconName = locked
            ? 'rotation-locked-symbolic'
            : 'rotation-allowed-symbolic';
    }
});

const OpdAutoRotateIndicator = GObject.registerClass(
class OpdAutoRotateIndicator extends SystemIndicator {
    _init(settings) {
        super._init();
        this._toggle = new OpdAutoRotateToggle(settings);
        this.quickSettingsItems.push(this._toggle);
    }
});

export default class AutoRotateToggleExtension extends Extension {
    enable() {
        this._settings = new Gio.Settings({schema_id: SCHEMA});
        this._lastToggleAt = 0;

        // 1. Quick Settings tile inside top-right control center
        this._qsIndicator = new OpdAutoRotateIndicator(this._settings);
        Main.panel.statusArea.quickSettings.addExternalIndicator(this._qsIndicator);

        // 2. Top-bar one-tap icon next to the virtual keyboard toggle
        this._topBtn = new PanelMenu.Button(0.0, 'Auto-Rotate Toggle', true);
        this._topIcon = new St.Icon({
            icon_name: 'rotation-allowed-symbolic',
            style_class: 'system-status-icon',
        });
        this._topBtn.add_child(this._topIcon);
        this._syncTopIcon();

        this._sigId = this._settings.connect(`changed::${KEY}`, () => this._syncTopIcon());
        this._topBtn.connect('button-press-event', () => {
            this._toggle();
            return Clutter.EVENT_STOP;
        });
        this._topBtn.connect('touch-event', (_actor, event) => {
            if (event.type() === Clutter.EventType.TOUCH_END) {
                this._toggle();
                return Clutter.EVENT_STOP;
            }
            return Clutter.EVENT_PROPAGATE;
        });
        Main.panel.addToStatusArea(this.uuid, this._topBtn, 2, 'right');
    }

    _syncTopIcon() {
        const locked = this._settings.get_boolean(KEY);
        this._topIcon.icon_name = locked
            ? 'rotation-locked-symbolic'
            : 'rotation-allowed-symbolic';
        this._topIcon.opacity = locked ? 130 : 255;
    }

    _toggle() {
        const now = Date.now();
        if (now - this._lastToggleAt < 400)
            return;
        this._lastToggleAt = now;
        const locked = this._settings.get_boolean(KEY);
        this._settings.set_boolean(KEY, !locked);
    }

    disable() {
        if (this._sigId && this._settings) {
            this._settings.disconnect(this._sigId);
            this._sigId = 0;
        }
        if (this._topBtn) {
            this._topBtn.destroy();
            this._topBtn = null;
        }
        if (this._qsIndicator) {
            this._qsIndicator.quickSettingsItems.forEach(item => item.destroy());
            this._qsIndicator.destroy();
            this._qsIndicator = null;
        }
        this._settings = null;
    }
}
