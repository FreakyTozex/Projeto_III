export type EventKind = "access" | "command";
export type UserRole = "admin" | "user";

export interface AuthUser {
  username: string;
  role: UserRole;
}

export interface ApiEvent {
  id: number;
  event_id: string;
  device_id: string;
  kind: EventKind;
  ts: string;
  user_id: string | null;
  success: boolean | null;
  reason: string | null;
  action: "lock" | "unlock" | "open" | null;
}

export interface Device {
  device_id: string;
  online: boolean;
  door_open: boolean;
  locked: boolean;
  last_seen: string | null;
}

export interface DailyStat {
  day: string;
  opened: number;
  denied: number;
  lockouts: number;
}

export interface Card {
  id: number;
  uid_hash: string;
  name: string;
  active: boolean;
}

export type LiveMessage =
  | { type: "event"; data: ApiEvent }
  | { type: "status"; data: Device };
