import { useQuery } from "@tanstack/react-query";
import { KeyRound, Lock, ShieldX, Vault, type LucideIcon } from "lucide-react";
import { api } from "../api";

const fmt = (n: number) => n.toLocaleString("pt-PT");

interface Kpi {
  label: string;
  value: string;
  hint: string;
  icon: LucideIcon;
  tone: string;
}

export default function KpiBand() {
  const { data: devices = [] } = useQuery({ queryKey: ["devices"], queryFn: api.devices });
  const { data: stats = [] } = useQuery({ queryKey: ["stats"], queryFn: api.daily });

  const today = stats.find((s) => s.day === new Date().toISOString().slice(0, 10));
  const online = devices.filter((d) => d.online).length;
  const locked = devices.filter((d) => d.locked).length;
  const lockouts = today?.lockouts ?? 0;

  const items: Kpi[] = [
    {
      label: "Caixas online",
      value: `${online}/${devices.length}`,
      hint: locked ? `${locked} bloqueada${locked > 1 ? "s" : ""}` : online === devices.length && devices.length > 0 ? "Todas ligadas" : "Verificar ligação",
      icon: Vault,
      tone: locked ? "alert" : "steel",
    },
    { label: "Acessos autorizados hoje", value: fmt(today?.opened ?? 0), hint: "PIN ou cartão válido", icon: KeyRound, tone: "in" },
    { label: "Acessos recusados hoje", value: fmt(today?.denied ?? 0), hint: "PIN ou cartão inválido", icon: ShieldX, tone: "out" },
    { label: "Bloqueios hoje", value: fmt(lockouts), hint: lockouts ? "Após 3 tentativas falhadas" : "Sem ocorrências", icon: Lock, tone: lockouts ? "alert" : "steel" },
  ];

  return (
    <section className="kpis" aria-label="Resumo do dia">
      {items.map(({ icon: Icon, ...k }) => (
        <div key={k.label} className={`kpi ${k.tone}`}>
          <span className="kpi-label"><Icon size={16} aria-hidden /> {k.label}</span>
          <strong className="kpi-value">{k.value}</strong>
          <span className="kpi-hint">{k.hint}</span>
        </div>
      ))}
    </section>
  );
}
