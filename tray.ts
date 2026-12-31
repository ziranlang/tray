import type { Resource } from "ziran";
import {
  tray_capabilities,
  tray_events,
  tray_hide,
  tray_show,
  tray_secondary_show,
  tray_secondary_hide,
  tray_secondary_events,
  tray_window
} from "./client.c";

export type TrayError = {
  ok: false;
  error: "unsupported" | "unavailable" | "invalid" | "io" | "protocol";
  message: string;
};
export type TrayItem =
  | { separator: true }
  | {
      id: string;
      label: string;
      enabled?: boolean;
      toggle?: "check" | "radio";
      checked?: boolean;
      children?: TrayItem[];
    };
export type TrayIndicator = {
  id: string;
  title: string;
  tooltip?: string;
  status?: "passive" | "active" | "attention";
  icon?: Resource;
  menu: TrayItem[];
};
export type TrayCapabilities = { ok: true; icon: boolean; window: boolean };
export type TrayEvent = { type: "activate" } | { type: "menu"; id: string };
export type TrayEvents = { ok: true; visible: boolean; events: TrayEvent[] };

/** Show or replace the status icon and its menu. */
export const showTray = tray_show as (
  indicator: TrayIndicator
) => { ok: true } | TrayError;
/** Remove the status icon. */
export const hideTray = tray_hide as () => { ok: true } | TrayError;
/** Drain activations; `visible` is true while a desktop host shows the icon. */
export const trayEvents = tray_events as () => TrayEvents | TrayError;
/** Withdraw or restore the application window while the program keeps running. */
export const setWindowVisible = tray_window as (
  visible: boolean
) => { ok: true } | TrayError;
export const trayCapabilities = tray_capabilities as () => TrayCapabilities;

/** Independent Linux status item with its own menu and activation queue. */
export const showSecondaryTray = tray_secondary_show as typeof showTray;
export const hideSecondaryTray = tray_secondary_hide as typeof hideTray;
export const secondaryTrayEvents = tray_secondary_events as typeof trayEvents;
