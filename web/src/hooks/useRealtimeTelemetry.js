import { useState, useEffect, useRef, useCallback } from 'react';
import { supabase } from '@/lib/supabaseClient';

// Standardized message structures
export const createDownlinkMessage = (sender, type, payload, ackRequired = true) => ({
  id: `cmd_${Date.now()}_${Math.random().toString(36).substr(2, 9)}`,
  sender, // 'PIT' | 'DIRECTOR'
  type, // 'COMMAND' | 'TARGET_PACE' | 'FLAG'
  payload,
  timestamp: Date.now(),
  ackRequired,
});

export const createUplinkMessage = (driverId, telemetry, activeCommand, commandAck) => ({
  driverId,
  telemetry: {
    speed: telemetry.speed,
    volts: telemetry.voltage,
    temp: telemetry.temp,
    lapTime: telemetry.raceTime,
    battery: telemetry.battery,
    lap: telemetry.lap,
  },
  activeCommand,
  commandAck,
  timestamp: Date.now(),
});

export const COMMAND_TYPES = {
  BOX_THIS_LAP: 'BOX_THIS_LAP',
  PACE_UP: 'PACE_UP',
  PACE_DOWN: 'PACE_DOWN',
  TARGET_PACE: 'TARGET_PACE',
  PUSH_HARD: 'PUSH_HARD',
  SAVE_ENERGY: 'SAVE_ENERGY',
  FLAG: 'FLAG',
};

export const COMMAND_STATUS = {
  SENT: 'SENT',
  DELIVERED: 'DELIVERED',
  ACKNOWLEDGED: 'ACKNOWLEDGED',
  EXPIRED: 'EXPIRED',
};

export function useRealtimeTelemetry(role = 'driver') {
  const [connectionMode, setConnectionMode] = useState('mock'); // 'websocket', 'supabase', 'mock'
  const [incomingCommands, setIncomingCommands] = useState([]);
  const [commandHistory, setCommandHistory] = useState([]);
  const [driverTelemetry, setDriverTelemetry] = useState(null);
  const [driverStrategyMode, setDriverStrategyMode] = useState(null);
  const [isOnline, setIsOnline] = useState(navigator.onLine);
  
  const channelRef = useRef(null);
  const commandTimeoutRef = useRef(null);
  // Dedupes the same command arriving via broadcast AND the commands-table
  // INSERT (different id schemes), keyed by payload text + arrival window.
  const recentPayloadsRef = useRef(new Map());
  // DB row ids already delivered to the driver via polling — prevents the
  // same PENDING row re-queueing every poll interval.
  const deliveredDbIdsRef = useRef(new Set());

  // Initialize connection - Use Supabase directly (skip WebSocket for demo)
  useEffect(() => {
    trySupabaseConnection();

    return () => {
      // Proper cleanup: remove channel from Supabase client registry
      if (channelRef.current) {
        supabase.removeChannel(channelRef.current);
        channelRef.current = null;
      }
    };
  }, [role]);

  const trySupabaseConnection = async () => {
    try {
      // Step 1: Remove any stale race_commands channels from previous mounts
      const existingChannels = supabase.getChannels();
      const staleRaceCommandsChannels = existingChannels.filter(ch => 
        ch.topic === 'realtime:race_commands'
      );
      
      for (const staleChannel of staleRaceCommandsChannels) {
        await supabase.removeChannel(staleChannel);
      }

      // Step 2: Query active flag from database on mount
      if (supabase?.from) {
        supabase.from('race_flags').select('active_flag').eq('id', 1).single().then(({ data }) => {
          if (data?.active_flag) {
            setDriverTelemetry(prev => ({ ...prev, flag: data.active_flag.toLowerCase() }));
          }
        }).catch(() => {});
      }

      // Step 3: ALL roles share ONE broadcast topic. Supabase broadcast is
      // topic-scoped: pit_command/driver_ack only reach clients joined to the
      // same channel name, so a per-role name silently drops every command.
      const channelName = 'race_commands';
      const channel = supabase.channel(channelName, {
        config: {
          broadcast: { self: true, ack: true },
          presence: { key: role },
        },
      });

      // Step 4: Chain ALL listeners BEFORE subscribe (fixes "cannot add postgres_changes after subscribe" error)
      channel
        // Broadcast events
        .on('broadcast', { event: 'pit_command' }, (payload) => {
          const data = payload?.payload || payload?.data || payload;
          if (role === 'driver' && data) {
            handleIncomingCommand(data);
          }
        })
        .on('broadcast', { event: 'director_command' }, (payload) => {
          const data = payload?.payload || payload?.data || payload;
          if (role === 'driver' && data) {
            handleIncomingCommand(data);
          }
        })
        .on('broadcast', { event: 'driver_ack' }, (payload) => {
          const data = payload?.payload || payload?.data || payload;
          if ((role === 'pit' || role === 'director') && data) {
            handleDriverAck(data);
          }
        })
        .on('broadcast', { event: 'driver_status' }, (payload) => {
          if (role === 'pit' || role === 'director') {
            if (payload?.payload?.telemetry) {
              setDriverTelemetry(payload.payload.telemetry);
            } else if (payload?.data?.telemetry) {
              setDriverTelemetry(payload.data.telemetry);
            }
          }
        })
        .on('broadcast', { event: 'flag_change' }, (payload) => {
          const flagData = payload?.payload?.flag || payload?.data?.flag || payload?.flag;
          if (flagData) {
            setDriverTelemetry(prev => ({ ...prev, flag: String(flagData).toLowerCase() }));
          }
        })
        .on('broadcast', { event: 'strategy_change' }, (payload) => {
          const modeData = payload?.payload?.mode || payload?.data?.mode || payload?.mode;
          if (modeData) {
            setDriverStrategyMode(String(modeData).toUpperCase());
          }
        })
        // Postgres changes (must be chained before subscribe)
        .on('postgres_changes', { event: 'INSERT', schema: 'public', table: 'commands' }, (payload) => {
          if (payload.new && role === 'driver') {
            handleIncomingCommand({
              id: payload.new.id,
              sender: 'PIT',
              type: payload.new.command_name,
              payload: payload.new.command_name,
              status: payload.new.status,
              timestamp: new Date(payload.new.created_at).getTime(),
            });
          }
        })
        .on('postgres_changes', { event: 'UPDATE', schema: 'public', table: 'commands' }, (payload) => {
          if (payload.new && payload.new.status === 'ACKNOWLEDGED') {
            handleDriverAck({
              commandId: payload.new.id,
              commandText: payload.new.command_name,
              timestamp: new Date(payload.new.acknowledged_at || Date.now()).getTime(),
            });
          }
        })
        .on('postgres_changes', { event: '*', schema: 'public', table: 'race_flags' }, (payload) => {
          if (payload.new && payload.new.active_flag) {
            setDriverTelemetry(prev => ({ ...prev, flag: payload.new.active_flag.toLowerCase() }));
          }
        })
        // Subscribe ONCE at the end (fixes WebSocket closure issues)
        .subscribe((status) => {
          if (status === 'SUBSCRIBED') {
            if (process.env.NODE_ENV === 'development') {
              console.log('[useRealtimeTelemetry] Supabase Realtime connected:', channelName);
            }
            setConnectionMode('supabase');
            channelRef.current = channel;
          } else if (status === 'CLOSED' || status === 'CHANNEL_ERROR') {
            if (process.env.NODE_ENV === 'development') {
              console.error('[useRealtimeTelemetry] Channel closed/error:', status);
            }
            setConnectionMode('mock');
          }
        });
    } catch (error) {
      console.error('[useRealtimeTelemetry] Supabase connection failed:', error);
      setConnectionMode('mock');
    }
  };

  const handleIncomingCommand = useCallback((commandData) => {
    if (!commandData) return;
    const normalized = {
      ...commandData,
      id: commandData.id || `cmd_${Date.now()}`,
      payload: commandData.payload || commandData.commandText || commandData.command_name || commandData.text || commandData.type,
      sender: commandData.sender || 'PIT',
      status: COMMAND_STATUS.DELIVERED,
    };

    const payloadKey = String(normalized.payload || '');
    const now = Date.now();
    const seenAt = recentPayloadsRef.current.get(payloadKey);
    if (payloadKey && seenAt && now - seenAt < 10000) return; // dup via 2nd path
    if (payloadKey) {
      recentPayloadsRef.current.set(payloadKey, now);
      // prune stale entries occasionally
      if (recentPayloadsRef.current.size > 50) {
        for (const [k, t] of recentPayloadsRef.current) {
          if (now - t > 60000) recentPayloadsRef.current.delete(k);
        }
      }
    }

    setIncomingCommands(prev => {
      // Avoid duplicate commands by id
      if (prev.some(c => c.id === normalized.id)) return prev;
      return [normalized, ...prev];
    });
    
    // Auto-expire commands after 30 seconds if not acknowledged
    if (commandData.ackRequired !== false) {
      commandTimeoutRef.current = setTimeout(() => {
        setIncomingCommands(prev => 
          prev.map(cmd => 
            cmd.id === normalized.id ? { ...cmd, status: COMMAND_STATUS.EXPIRED } : cmd
          )
        );
      }, 30000);
    }
  }, []);

  const handleDriverAck = useCallback((ackData) => {
    if (!ackData || (!ackData.commandId && !ackData.commandText)) {
      console.error('[handleDriverAck] Invalid ackData:', ackData);
      return;
    }

    try {
      setCommandHistory(prev =>
        prev.map(cmd => {
          const match = (ackData.commandId && cmd.id === ackData.commandId) ||
                        (ackData.commandText && (cmd.payload === ackData.commandText || cmd.type === ackData.commandText));
          return match
            ? { ...cmd, status: COMMAND_STATUS.ACKNOWLEDGED, ackedAt: ackData.timestamp || Date.now() }
            : cmd;
        })
      );
    } catch (error) {
      console.error('[handleDriverAck] Error updating command history:', error);
    }
  }, []);

  // Send command (for pit/director)
  const sendCommand = useCallback((type, payload) => {
    const sender = role === 'pit' ? 'PIT' : 'DIRECTOR';
    const commandText = payload || type;
    const command = createDownlinkMessage(sender, type, commandText, true);

    setCommandHistory(prev => [...prev, { ...command, status: COMMAND_STATUS.SENT }]);

    // Persist to Supabase commands table
    if (supabase?.from) {
      supabase.from('commands').insert({
        session_id: 'race-session-48v',
        command_name: commandText,
        status: 'PENDING',
      }).then(() => {}).catch(err => console.debug('[sendCommand] Supabase insert note:', err?.message));
    }

    if (connectionMode === 'supabase' && channelRef.current) {
      try {
        const event = role === 'pit' ? 'pit_command' : 'director_command';
        channelRef.current.send({
          type: 'broadcast',
          event,
          payload: command,
        });
      } catch (error) {
        console.error('[sendCommand] Supabase send error:', error);
      }
    } else {
      if (process.env.NODE_ENV === 'development') {
        console.log('Mock mode - command logged locally:', command);
      }
    }

    return command;
  }, [role, connectionMode, channelRef]);

  // Send acknowledgment (for driver)
  const sendAck = useCallback((commandId, commandText) => {
    if (!commandId && !commandText) {
      console.error('[sendAck] Invalid ack target:', { commandId, commandText });
      return;
    }

    const ack = {
      commandId: commandId || `ack_${Date.now()}`,
      commandText: commandText || '',
      status: COMMAND_STATUS.ACKNOWLEDGED,
      timestamp: Date.now(),
    };

    // Remove from incoming commands queue immediately
    setIncomingCommands(prev => prev.filter(cmd => (commandId && cmd.id !== commandId) || (commandText && cmd.payload !== commandText)));

    // Persist acknowledgment to Supabase commands table
    if (supabase?.from) {
      const updateData = {
        status: 'ACKNOWLEDGED',
        acknowledged_at: new Date().toISOString(),
      };
      if (typeof commandId === 'number' || /^\d+$/.test(String(commandId))) {
        supabase.from('commands').update(updateData).eq('id', Number(commandId)).then(() => {}).catch(() => {});
      } else if (commandText) {
        supabase.from('commands').update(updateData).eq('command_name', commandText).then(() => {}).catch(() => {});
      } else {
        supabase.from('commands').update(updateData).order('created_at', { ascending: false }).limit(1).then(() => {}).catch(() => {});
      }
    }

    if (connectionMode === 'supabase' && channelRef.current) {
      try {
        channelRef.current.send({
          type: 'broadcast',
          event: 'driver_ack',
          payload: ack,
        });
      } catch (error) {
        console.error('[sendAck] Supabase send error:', error);
      }
    } else {
      if (process.env.NODE_ENV === 'development') {
        console.log('Mock mode - acknowledgment logged locally:', ack);
      }
    }
  }, [connectionMode]);

  // Broadcast driver status (for driver)
  const broadcastDriverStatus = useCallback((telemetry, activeCommand = null) => {
    const status = createUplinkMessage('driver-1', telemetry, activeCommand, null);

    if (connectionMode === 'supabase' && channelRef.current) {
      try {
        channelRef.current.send({
          type: 'broadcast',
          event: 'driver_status',
          payload: status,
        });
      } catch (error) {
        console.error('[broadcastDriverStatus] Supabase send error:', error);
      }
    }
  }, [connectionMode]);

  // Broadcast flag change (for pit/director)
  const broadcastFlagChange = useCallback((flag) => {
    const flagUpper = String(flag).toUpperCase();
    if (supabase?.from) {
      supabase.from('race_flags').update({
        active_flag: flagUpper,
        updated_at: new Date().toISOString(),
      }).eq('id', 1).then(() => {}).catch(err => console.debug('[broadcastFlagChange] DB note:', err?.message));
    }

    if (connectionMode === 'supabase' && channelRef.current) {
      try {
        channelRef.current.send({
          type: 'broadcast',
          event: 'flag_change',
          payload: { flag: flagUpper },
        });
      } catch (error) {
        console.error('[broadcastFlagChange] Supabase send error:', error);
      }
    } else {
      if (process.env.NODE_ENV === 'development') {
        console.log('Mock mode - flag change logged locally:', flag);
      }
    }
  }, [connectionMode]);

  // Broadcast strategy change (for pit)
  const broadcastStrategyChange = useCallback((mode) => {
    const modeUpper = String(mode).toUpperCase();
    // Persist so drivers receive it via race_flags polling even when
    // Realtime broadcast is unavailable.
    if (supabase?.from) {
      supabase.from('race_flags').update({
        active_mode: modeUpper,
        updated_at: new Date().toISOString(),
      }).eq('id', 1).then(() => {}).catch(err => console.debug('[broadcastStrategyChange] DB note:', err?.message));
    }
    if (channelRef.current) {
      try {
        channelRef.current.send({
          type: 'broadcast',
          event: 'strategy_change',
          payload: { mode: modeUpper },
        });
      } catch (error) {
        console.error('[broadcastStrategyChange] Supabase send error:', error);
      }
    } else {
      if (process.env.NODE_ENV === 'development') {
        console.log('Mock mode - strategy change logged locally:', modeUpper);
      }
    }
  }, [connectionMode]);

  // --- Polling fallbacks -------------------------------------------------
  // Realtime broadcast/postgres_changes can silently fail (publication not
  // enabled, channel errors, mock client). These polls guarantee delivery
  // over plain REST, which we verified works against the live project.

  // Driver: pick up PENDING commands every 4s (last 90s only, so old rows
  // don't resurrect on page load). Dedup by row id inside handleIncomingCommand.
  useEffect(() => {
    if (role !== 'driver' || !supabase?.from) return undefined;
    const poll = setInterval(async () => {
      if (document.hidden) return;
      try {
        const since = new Date(Date.now() - 90_000).toISOString();
        const { data, error } = await supabase
          .from('commands')
          .select('id,command_name,status,created_at')
          .eq('status', 'PENDING')
          .gte('created_at', since)
          .order('created_at', { ascending: false })
          .limit(10);
        if (error || !data?.length) return;
        data.forEach((row) => {
          if (deliveredDbIdsRef.current.has(row.id)) return;
          deliveredDbIdsRef.current.add(row.id);
          if (deliveredDbIdsRef.current.size > 200) {
            deliveredDbIdsRef.current = new Set(
              [...deliveredDbIdsRef.current].slice(-100));
          }
          handleIncomingCommand({
            id: row.id,
            sender: 'PIT',
            type: row.command_name,
            payload: row.command_name,
            status: row.status,
            timestamp: new Date(row.created_at).getTime(),
          });
        });
      } catch { /* polling is best-effort */ }
    }, 4000);
    return () => clearInterval(poll);
  }, [role]);

  // Pit/director: see driver ACKNOWLEDGED updates every 5s so the ack panel
  // resolves even when driver_ack broadcast/postgres_changes is unavailable.
  useEffect(() => {
    if (role === 'driver' || !supabase?.from) return undefined;
    const poll = setInterval(async () => {
      if (document.hidden) return;
      try {
        const { data, error } = await supabase
          .from('commands')
          .select('command_name,status,acknowledged_at,created_at')
          .eq('status', 'ACKNOWLEDGED')
          .order('created_at', { ascending: false })
          .limit(10);
        if (error || !data?.length) return;
        data.forEach((row) => {
          setCommandHistory((prev) => {
            // Mark only the MOST RECENT unacked entry matching this command
            // text, so duplicate commands don't all flip at once.
            const idx = [...prev].map((c, i) => ({ c, i }))
              .reverse()
              .find(({ c }) => c.status !== COMMAND_STATUS.ACKNOWLEDGED &&
                (c.payload === row.command_name || c.type === row.command_name));
            if (!idx) return prev;
            const next = [...prev];
            next[idx.i] = {
              ...next[idx.i],
              status: COMMAND_STATUS.ACKNOWLEDGED,
              ackedAt: new Date(row.acknowledged_at || Date.now()).getTime(),
            };
            return next;
          });
        });
      } catch { /* polling is best-effort */ }
    }, 5000);
    return () => clearInterval(poll);
  }, [role]);

  // Driver: poll race_flags for flag + strategy mode every 5s so both
  // arrive even with no Realtime at all.
  useEffect(() => {
    if (role !== 'driver' || !supabase?.from) return undefined;
    const poll = setInterval(async () => {
      if (document.hidden) return;
      try {
        const { data, error } = await supabase
          .from('race_flags')
          .select('active_flag,active_mode')
          .eq('id', 1)
          .single();
        if (error || !data) return;
        if (data.active_flag) {
          setDriverTelemetry((prev) => ({
            ...prev, flag: String(data.active_flag).toLowerCase(),
          }));
        }
        if (data.active_mode) {
          setDriverStrategyMode(String(data.active_mode).toUpperCase());
        }
      } catch { /* polling is best-effort */ }
    }, 5000);
    return () => clearInterval(poll);
  }, [role]);

  // Online/offline detection
  useEffect(() => {
    const handleOnline = () => setIsOnline(true);
    const handleOffline = () => setIsOnline(false);
    window.addEventListener('online', handleOnline);
    window.addEventListener('offline', handleOffline);
    return () => {
      window.removeEventListener('online', handleOnline);
      window.removeEventListener('offline', handleOffline);
    };
  }, []);

  return {
    connectionMode,
    isOnline,
    incomingCommands,
    commandHistory,
    driverTelemetry,
    driverStrategyMode,
    setDriverStrategyMode,
    sendCommand,
    sendAck,
    broadcastDriverStatus,
    broadcastFlagChange,
    broadcastStrategyChange,
  };
}
