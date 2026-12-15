import { useState, type FormEvent } from "react";
import { LogIn, Vault } from "lucide-react";

interface LoginPageProps {
  pending: boolean;
  error?: string;
  onLogin: (credentials: { username: string; password: string }) => void;
}

export default function LoginPage({ pending, error, onLogin }: LoginPageProps) {
  const [username, setUsername] = useState("");
  const [password, setPassword] = useState("");

  function submit(event: FormEvent<HTMLFormElement>) {
    event.preventDefault();
    onLogin({ username: username.trim(), password });
  }

  return (
    <main className="login-shell">
      <section className="panel login-card" aria-labelledby="login-title">
        <div className="login-brand">
          <span className="brand-mark"><Vault size={20} aria-hidden /></span>
          <span>Cofre ATM</span>
        </div>
        <h1 id="login-title">Iniciar sessão</h1>
        <p className="muted">Acede ao painel com as tuas credenciais.</p>
        <form className="login-form" onSubmit={submit}>
          <label>
            Utilizador
            <input
              autoComplete="username"
              value={username}
              onChange={(event) => setUsername(event.target.value)}
              required
            />
          </label>
          <label>
            Palavra-passe
            <input
              type="password"
              autoComplete="current-password"
              value={password}
              onChange={(event) => setPassword(event.target.value)}
              required
            />
          </label>
          {error && <p className="error" role="alert">{error}</p>}
          <button type="submit" disabled={pending}>
            <LogIn size={16} aria-hidden /> {pending ? "A autenticar…" : "Entrar"}
          </button>
        </form>
      </section>
    </main>
  );
}
