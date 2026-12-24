'use strict';
export function update(value) {
    const now = new Date(1766500000000 + Math.floor(engine.runtime * 1000));
    const fmt = new Intl.DateTimeFormat('en-US', {
        weekday: 'short', month: 'short', day: '2-digit', hour: '2-digit', minute: '2-digit', second: '2-digit'
    });
    return fmt.format(now);
}
