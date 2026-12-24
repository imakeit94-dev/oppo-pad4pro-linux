// SPDX-License-Identifier: GPL-2.0-or-later
// One-tap GNOME Shell 50 top-bar toggle for the on-screen keyboard.
import Clutter from 'gi://Clutter';
import St from 'gi://St';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import * as PanelMenu from 'resource:///org/gnome/shell/ui/panelMenu.js';

export default class OskToggleExtension extends Extension {
    enable() {
        this._indicator = new PanelMenu.Button(0.0, 'OSK Toggle', true);
        const icon = new St.Icon({
            icon_name: 'input-keyboard-symbolic',
            style_class: 'system-status-icon',
        });
        this._indicator.add_child(icon);
        this._indicator.connect('button-press-event', () => {
            this._toggleOsk();
            return Clutter.EVENT_STOP;
        });
        this._indicator.connect('touch-event', (_actor, event) => {
            if (event.type() === Clutter.EventType.TOUCH_END) {
                this._toggleOsk();
                return Clutter.EVENT_STOP;
            }
            return Clutter.EVENT_PROPAGATE;
        });
        Main.panel.addToStatusArea(this.uuid, this._indicator, 1, 'right');
    }

    _toggleOsk() {
        const kb = Main.keyboard;
        if (!kb)
            return;
        if (kb.visible) {
            kb.close();
        } else {
            const monitor = Main.layoutManager.focusIndex >= 0
                ? Main.layoutManager.focusIndex
                : Main.layoutManager.primaryIndex;
            kb.open(monitor);
        }
    }

    disable() {
        if (this._indicator) {
            this._indicator.destroy();
            this._indicator = null;
        }
    }
}
