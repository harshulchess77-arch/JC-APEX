import React from 'react';
import { Link } from 'react-router-dom';
import { ArrowLeft, Shield } from 'lucide-react';

export default function PrivacyPolicy() {
  return (
    <div className="min-h-screen bg-background text-foreground px-4 py-12">
      <div className="max-w-2xl mx-auto">
        <Link to="/" className="inline-flex items-center gap-2 text-xs font-mono text-muted-foreground hover:text-primary mb-8">
          <ArrowLeft className="w-3 h-3" /> Back to home
        </Link>
        <div className="flex items-center gap-3 mb-6">
          <Shield className="w-6 h-6 text-primary" />
          <h1 className="text-2xl font-bold">Privacy Policy</h1>
        </div>
        <div className="space-y-6 text-sm text-muted-foreground leading-relaxed">
          <section>
            <h2 className="text-base font-semibold text-foreground mb-2">What we collect</h2>
            <p>JC APEX collects vehicle telemetry (battery voltage, current, temperature, GPS position, lap timing) transmitted from race hardware via the onboard gateway, race commands sent between pit crew and driver, and operator account roles used for access control. We do not collect personal information beyond what is required to operate the platform.</p>
          </section>
          <section>
            <h2 className="text-base font-semibold text-foreground mb-2">How we use it</h2>
            <p>Telemetry and command data is used solely to provide live race monitoring, strategy recommendations, and pit-to-driver communications during events. Data is stored in Supabase and retained for race analysis and review.</p>
          </section>
          <section>
            <h2 className="text-base font-semibold text-foreground mb-2">Access control</h2>
            <p>Access to the platform is controlled by role-based passcodes (Pit Crew, Driver, Race Director, Demo). Passcodes are verified server-side where configured. Session state is stored in your browser's local storage.</p>
          </section>
          <section>
            <h2 className="text-base font-semibold text-foreground mb-2">Data sharing</h2>
            <p>We do not sell or share telemetry or account data with third parties. Data is hosted on Supabase (database/realtime) and Vercel (web hosting).</p>
          </section>
          <section>
            <h2 className="text-base font-semibold text-foreground mb-2">Contact</h2>
            <p>For privacy questions, contact the JC APEX team through your race organizer.</p>
          </section>
        </div>
      </div>
    </div>
  );
}
