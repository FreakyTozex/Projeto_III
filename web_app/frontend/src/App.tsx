import { useEffect, useState } from "react";
import { useMutation, useQuery, useQueryClient } from "@tanstack/react-query";
import { CreditCard, LayoutDashboard, LogOut, Vault } from "lucide-react";
import { useLive } from "./useLive";
import KpiBand from "./components/KpiBand";
import DevicePanel from "./components/DevicePanel";
import EventFeed from "./components/EventFeed";
import CardsPage from "./components/CardsPage";
import LoginPage from "./components/LoginPage";
import { api } from "./api";
import type { AuthUser } from "./types";

type Tab = "panel" | "cards";

export default function App() {
  const queryClient = useQueryClient();
  const auth = useQuery<AuthUser | null>({ queryKey: ["auth"], queryFn: api.me, retry: false });
  const user = auth.data ?? null;
  const connected = useLive(user !== null);
  const [tab, setTab] = useState<Tab>("panel");
  const date = new Date().toLocaleDateString("pt-PT", { weekday: "long", day: "numeric", month: "long" });
  const login = useMutation({
    mutationFn: api.login,
    onSuccess: (loggedInUser) => queryClient.setQueryData(["auth"], loggedInUser),
  });
  const logout = useMutation({
    mutationFn: api.logout,
    onSettled: () => {
      queryClient.removeQueries({ predicate: (query) => query.queryKey[0] !== "auth" });
      queryClient.setQueryData<AuthUser | null>(["auth"], null);
    },
  });
  const isAdmin = user?.role === "admin";
  const activeTab: Tab = isAdmin ? tab : "panel";

  useEffect(() => {
    const expireSession = () => {
      queryClient.removeQueries({ predicate: (query) => query.queryKey[0] !== "auth" });
      queryClient.setQueryData<AuthUser | null>(["auth"], null);
    };
    window.addEventListener("auth-expired", expireSession);
    return () => window.removeEventListener("auth-expired", expireSession);
  }, [queryClient]);

  if (auth.isLoading) {
    return <main className="login-shell"><p className="muted">A verificar sessão…</p></main>;
  }

  if (!user) {
    return (
      <LoginPage
        pending={login.isPending}
        error={login.error?.message}
        onLogin={(credentials) => login.mutate(credentials)}
      />
    );
  }

  return (
    <div className="app">
      <aside className="sidebar">
        <div className="brand">
          <span className="brand-mark"><Vault size={20} aria-hidden /></span>
          <span>Cofre ATM</span>
        </div>
        <p className="role-label">{isAdmin ? "Administrador" : "Utilizador"} · {user.username}</p>
        <nav aria-label="Secções">
          <button className={activeTab === "panel" ? "nav on" : "nav"} onClick={() => setTab("panel")} aria-current={activeTab === "panel" ? "page" : undefined}>
            <LayoutDashboard size={18} aria-hidden /> Painel
          </button>
          {isAdmin && (
            <button className={activeTab === "cards" ? "nav on" : "nav"} onClick={() => setTab("cards")} aria-current={activeTab === "cards" ? "page" : undefined}>
              <CreditCard size={18} aria-hidden /> Cartões
            </button>
          )}
        </nav>
        <button className="logout" onClick={() => logout.mutate()} disabled={logout.isPending}>
          <LogOut size={16} aria-hidden /> Terminar sessão
        </button>
        <span className="live" role="status">
          <span className={`dot ${connected ? "on" : "off"}`} aria-hidden />
          {connected ? "Em direto" : "A reconectar…"}
        </span>
      </aside>

      <main>
        <header className="page-head">
          <h1>{activeTab === "panel" ? "Painel" : "Cartões"}</h1>
          <span className="muted">{date}</span>
        </header>
        {activeTab === "panel" ? (
          <>
            <KpiBand />
            <div className="layout">
              <EventFeed />
              <DevicePanel isAdmin={isAdmin} />
            </div>
          </>
        ) : (
          isAdmin && <CardsPage />
        )}
      </main>
    </div>
  );
}
