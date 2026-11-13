import React, { createContext, useState, useContext, useEffect } from 'react';
import { logger } from '@/utils/logger';
import { supabase } from '@/lib/supabaseClient';

const PasscodeAuthContext = createContext(null);

const STORAGE_KEY = 'jc_apex_passcode_auth';

// SECURITY: Rate limiting configuration
const MAX_LOGIN_ATTEMPTS = 5;
const LOCKOUT_DURATION_MS = 300000; // 5 minutes

export const ROLE_PASSCODES = {
  demo: 'DEMO@55',
  pit: 'PEGATSA@55',
  driver: 'DGATSA@55',
  director: 'RDGATSA@55',
};

export const PASSCODE_ROLE_MAP = {
  'DEMO@55': {
    role: 'demo',
    userRole: 'demo',
    route: '/pit',
    isDemoMode: true,
    label: 'DEMO OPERATOR',
  },
  'PEGATSA@55': {
    role: 'pit',
    userRole: 'pit',
    route: '/pit',
    isDemoMode: false,
    label: 'PIT ENGINEER',
  },
  'DGATSA@55': {
    role: 'driver',
    userRole: 'driver',
    route: '/driver',
    isDemoMode: false,
    label: 'DRIVER',
  },
  'RDGATSA@55': {
    role: 'director',
    userRole: 'director',
    route: '/pit', // RDGATSA@55 routes to /pit with elevated director controls
    isDemoMode: false,
    label: 'RACE DIRECTOR',
  },
};

// Legacy fallback passcodes for backwards compatibility in test environments
export const VALID_PASSCODE = '2026';

export const ROLE_DASHBOARDS = {
  demo: '/pit',
  pit: '/pit',
  driver: '/driver',
  director: '/pit', // Race Director default dashboard is /pit with elevated controls
};

export const PasscodeAuthProvider = ({ children }) => {
  // Rate limiting state
  const [loginAttempts, setLoginAttempts] = useState(0);
  const [lastAttemptTime, setLastAttemptTime] = useState(0);
  const [isLockedOut, setIsLockedOut] = useState(false);

  // Synchronous restoration on mount to prevent any auth redirect race condition
  const initial = (() => {
    try {
      const raw = localStorage.getItem(STORAGE_KEY) || sessionStorage.getItem(STORAGE_KEY);
      const saved = raw ? JSON.parse(raw) : null;
      const roleSaved = localStorage.getItem('jc_apex_user_role') || sessionStorage.getItem('jc_apex_user_role');
      const sessionIdSaved = localStorage.getItem('jc_apex_session_id') || sessionStorage.getItem('jc_apex_session_id');

      if (saved && saved.isAuthed) {
        const effectiveRole = saved.userRole || saved.role || roleSaved || 'pit';
        return {
          isAuthed: true,
          role: effectiveRole,
          userRole: effectiveRole,
          isDemoMode: Boolean(saved.isDemoMode),
          sessionId: saved.sessionId || sessionIdSaved || 'race-session-48v',
        };
      }
      if (roleSaved) {
        return {
          isAuthed: true,
          role: roleSaved,
          userRole: roleSaved,
          isDemoMode: roleSaved === 'demo',
          sessionId: sessionIdSaved || 'race-session-48v',
        };
      }
    } catch (err) {
      if (process.env.NODE_ENV === 'development') {
        logger.warn('[PasscodeAuth] Failed reading saved session:', err);
      }
    }
    return {
      isAuthed: false,
      role: null,
      userRole: null,
      isDemoMode: false,
      sessionId: 'race-session-48v',
    };
  })();

  const [role, setRole] = useState(initial.role);
  const [userRole, setUserRole] = useState(initial.userRole);
  const [sessionId, setSessionId] = useState(initial.sessionId);
  const [isDemoMode, setIsDemoMode] = useState(initial.isDemoMode);
  const [isAuthed, setIsAuthed] = useState(initial.isAuthed);
  const [loading, setLoading] = useState(false);

  useEffect(() => {
    try {
      const raw = localStorage.getItem(STORAGE_KEY) || sessionStorage.getItem(STORAGE_KEY);
      const saved = raw ? JSON.parse(raw) : null;
      const roleSaved = localStorage.getItem('jc_apex_user_role') || sessionStorage.getItem('jc_apex_user_role');
      const sessionIdSaved = localStorage.getItem('jc_apex_session_id') || sessionStorage.getItem('jc_apex_session_id');

      if (saved && saved.isAuthed) {
        const effectiveRole = saved.userRole || saved.role || roleSaved || 'pit';
        setRole(effectiveRole);
        setUserRole(effectiveRole);
        setIsDemoMode(Boolean(saved.isDemoMode));
        setSessionId(saved.sessionId || sessionIdSaved || 'race-session-48v');
        setIsAuthed(true);
        if (process.env.NODE_ENV === 'development') {
          logger.log('[PasscodeAuth] Session restored from storage:', { effectiveRole, sessionId: saved.sessionId });
        }
      }
    } catch {
      // ignore malformed storage
    }
    setLoading(false);
  }, []);

  /**
   * Local passcode verification (fallback when Supabase RPC unavailable).
   * NOTE: passcodes remain in the client bundle as a fallback - see
   * database/migrations/RLS_TEST_CHECKLIST.md "Known residual risks".
   */
  const verifyLocally = (passcode, selectedRole) => {
    // 1. Direct Passcode Map Check (Primary authentication)
    let match = PASSCODE_ROLE_MAP[passcode];

    // 2. Selected role fallback check
    if (!match && selectedRole && ROLE_PASSCODES[selectedRole] === passcode) {
      match = PASSCODE_ROLE_MAP[ROLE_PASSCODES[selectedRole]];
    }

    // 3. Fallback for legacy test passcodes
    if (!match && (passcode === VALID_PASSCODE || passcode === '2025')) {
      const fallbackRole = selectedRole || 'demo';
      match = {
        role: fallbackRole,
        userRole: fallbackRole,
        route: ROLE_DASHBOARDS[fallbackRole] || '/pit',
        isDemoMode: true,
        label: 'DEMO MODE',
      };
    }
    return match || null;
  };

  const applySuccessfulLogin = (match) => {
    // Reset attempts on successful login
    setLoginAttempts(0);
    setIsLockedOut(false);

    const activeSessionId = sessionId || 'race-session-48v';
    setRole(match.role);
    setUserRole(match.userRole);
    setIsDemoMode(match.isDemoMode);
    setIsAuthed(true);

    const sessionPayload = {
      isAuthed: true,
      role: match.role,
      userRole: match.userRole,
      isDemoMode: match.isDemoMode,
      route: match.route,
      sessionId: activeSessionId,
      timestamp: Date.now(),
    };

    try {
      // SECURITY WARNING: localStorage is vulnerable to XSS attacks.
      // Migration to HttpOnly cookies with Supabase Auth is recommended before production.
      localStorage.setItem(STORAGE_KEY, JSON.stringify(sessionPayload));
      sessionStorage.setItem(STORAGE_KEY, JSON.stringify(sessionPayload));
      localStorage.setItem('jc_apex_user_role', match.userRole);
      sessionStorage.setItem('jc_apex_user_role', match.userRole);
      localStorage.setItem('jc_apex_session_id', activeSessionId);
      sessionStorage.setItem('jc_apex_session_id', activeSessionId);
    } catch (err) {
      if (process.env.NODE_ENV === 'development') {
        logger.warn('[PasscodeAuth] Storage write warning:', err);
      }
    }

    return {
      success: true,
      role: match.role,
      userRole: match.userRole,
      route: match.route,
      isDemoMode: match.isDemoMode,
      sessionId: activeSessionId,
    };
  };

  /**
   * Universal Login supporting both:
   * login(passcode)
   * login(selectedRole, passcode)
   *
   * SECURITY: Server-side verification via Supabase RPC `authenticate_passcode`
   * (SECURITY DEFINER function, see database/JCAPEX.sql STEP 8b). Falls back to
   * local verification if the RPC is unavailable (e.g. migration not yet applied
   * or demo mode without Supabase env vars) so login UX is never broken.
   *
   * Rate limiting implemented to prevent brute force attacks.
   */
  const login = async (roleOrPasscode, maybePasscode) => {
    const now = Date.now();

    // Check if locked out
    if (isLockedOut && (now - lastAttemptTime < LOCKOUT_DURATION_MS)) {
      const remainingTime = Math.ceil((LOCKOUT_DURATION_MS - (now - lastAttemptTime)) / 1000);
      return {
        success: false,
        error: `Too many failed attempts. Try again in ${remainingTime} seconds.`
      };
    }

    // Reset lockout if time has passed
    if (isLockedOut && (now - lastAttemptTime >= LOCKOUT_DURATION_MS)) {
      setIsLockedOut(false);
      setLoginAttempts(0);
    }

    // Check rate limit
    if (loginAttempts >= MAX_LOGIN_ATTEMPTS) {
      setIsLockedOut(true);
      setLastAttemptTime(now);
      return {
        success: false,
        error: 'Too many failed attempts. Account locked for 5 minutes.'
      };
    }

    let passcode = '';
    let selectedRole = null;

    if (maybePasscode !== undefined && maybePasscode !== null) {
      passcode = String(maybePasscode).trim();
      selectedRole = roleOrPasscode;
    } else {
      passcode = String(roleOrPasscode || '').trim();
    }

    // ---- Server-side verification (preferred) ----
    let match = null;
    let serverVerified = false;

    try {
      if (supabase?.rpc) {
        const { data, error } = await supabase.rpc('authenticate_passcode', {
          p_passcode: passcode,
        });

        if (!error && data?.success) {
          match = {
            role: data.role,
            userRole: data.userRole || data.role,
            route: data.route || ROLE_DASHBOARDS[data.role] || '/pit',
            isDemoMode: Boolean(data.isDemoMode),
            label: data.label || 'OPERATOR',
          };
          serverVerified = true;
        } else if (error && error.code !== 'PGRST202' && !String(error.message || '').includes('Could not find')) {
          // RPC exists but failed for another reason - log and fall through to local
          if (process.env.NODE_ENV === 'development') {
            logger.warn('[PasscodeAuth] RPC auth error, falling back to local:', error.message);
          }
        }
        // PGRST202 / "Could not find" = function not deployed yet -> local fallback
      }
    } catch (rpcErr) {
      if (process.env.NODE_ENV === 'development') {
        logger.warn('[PasscodeAuth] RPC unavailable, falling back to local:', rpcErr?.message);
      }
    }

    // ---- Local fallback ----
    if (!match) {
      match = verifyLocally(passcode, selectedRole);
    }

    if (match) {
      if (process.env.NODE_ENV === 'development' && serverVerified) {
        logger.log('[PasscodeAuth] Server-side verification succeeded');
      }
      return applySuccessfulLogin(match);
    }

    // Increment failed attempt counter
    const newAttempts = loginAttempts + 1;
    setLoginAttempts(newAttempts);
    setLastAttemptTime(now);

    // SECURITY: Log failed authentication attempts for monitoring
    if (process.env.NODE_ENV === 'development') {
      console.warn('[AUTH_FAIL]', {
        timestamp: new Date().toISOString(),
        role: selectedRole || roleOrPasscode,
        attempts: newAttempts,
        lockedOut: newAttempts >= MAX_LOGIN_ATTEMPTS
      });
    }

    const remaining = MAX_LOGIN_ATTEMPTS - newAttempts;
    return {
      success: false,
      error: `Invalid passcode. ${remaining} attempts remaining.`
    };
  };

  const logout = () => {
    setRole(null);
    setUserRole(null);
    setIsDemoMode(false);
    setIsAuthed(false);
    try {
      localStorage.removeItem(STORAGE_KEY);
      sessionStorage.removeItem(STORAGE_KEY);
      localStorage.removeItem('jc_apex_user_role');
      sessionStorage.removeItem('jc_apex_user_role');
      localStorage.removeItem('jc_apex_session_id');
      sessionStorage.removeItem('jc_apex_session_id');
    } catch {}
  };

  return (
    <PasscodeAuthContext.Provider
      value={{
        role,
        userRole: userRole || role,
        sessionId,
        setSessionId,
        isDemoMode,
        setIsDemoMode,
        isAuthed,
        loading,
        login,
        logout,
      }}
    >
      {children}
    </PasscodeAuthContext.Provider>
  );
};

export const usePasscodeAuth = () => {
  const ctx = useContext(PasscodeAuthContext);
  if (!ctx) {
    throw new Error('usePasscodeAuth must be used within PasscodeAuthProvider');
  }
  return ctx;
};