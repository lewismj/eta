/**
 * Named icons for panels and cards ('icon "database"), from Lucide
 * (https://lucide.dev, ISC licence; database and server derive from Feather,
 * MIT). The build ships Lucide's licence as licenses/lucide.txt beside the
 * bundle (vite.config.ts), since the minifier drops the per-file banners.
 * Only the icons listed here are
 * bundled: each is imported by name, so adding one is one line. An unknown
 * name draws nothing.
 */

import type { Component } from 'solid-js';
import { Dynamic } from 'solid-js/web';
import type { LucideProps } from 'lucide-solid';
import ChartLine from 'lucide-solid/icons/chart-line';
import Cloud from 'lucide-solid/icons/cloud';
import Cpu from 'lucide-solid/icons/cpu';
import Database from 'lucide-solid/icons/database';
import FileText from 'lucide-solid/icons/file-text';
import FlaskConical from 'lucide-solid/icons/flask-conical';
import FolderOpen from 'lucide-solid/icons/folder-open';
import Key from 'lucide-solid/icons/key';
import Layers from 'lucide-solid/icons/layers';
import LogIn from 'lucide-solid/icons/log-in';
import Network from 'lucide-solid/icons/network';
import Play from 'lucide-solid/icons/play';
import Server from 'lucide-solid/icons/server';
import Settings from 'lucide-solid/icons/settings';
import ShieldCheck from 'lucide-solid/icons/shield-check';
import User from 'lucide-solid/icons/user';
import Workflow from 'lucide-solid/icons/workflow';

/** Lucide's own names, as Eta code writes them. */
export const ICONS: Record<string, Component<LucideProps>> = {
  'chart-line': ChartLine,
  cloud: Cloud,
  cpu: Cpu,
  database: Database,
  'file-text': FileText,
  'flask-conical': FlaskConical,
  'folder-open': FolderOpen,
  key: Key,
  layers: Layers,
  'log-in': LogIn,
  network: Network,
  play: Play,
  server: Server,
  settings: Settings,
  'shield-check': ShieldCheck,
  user: User,
  workflow: Workflow,
};

export const hasIcon = (name: unknown): name is string => typeof name === 'string' && name in ICONS;

/** A decorative icon (hidden from screen readers: the title says it). */
export function Icon(props: { name: string; size?: number }) {
  return (
    <span class="ui-icon" aria-hidden="true" data-icon={props.name}>
      <Dynamic component={ICONS[props.name]} size={props.size ?? 20} stroke-width={1.5} />
    </span>
  );
}
