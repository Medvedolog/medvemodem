// SPDX-License-Identifier: GPL-3.0-only
// One long piece of work beside the bot's loop: in a task of its own, one of a name at a time, ended at its limit. The
// answer (null when it broke or ran out of time) comes back on the loop.
'use strict';
import * as uloop from 'uloop';
import * as ubus from 'ubus';
import { UBUS_SOCKET, state } from './conf.uc';

function noInput() { return null; }
function busy(name) { return !!state.jobs?.[name]; }
// a task's kill() sends SIGTERM alone, and the bot's own handler of it comes with the fork: a task waiting in a read
// went on past its limit and past the bot's stop (audit of r70)
function finish(task) {
    let pid = null;
    try { pid = task.pid(); } catch (e) {}
    if (type(pid) == 'int' && pid > 1) system('kill -9 ' + pid + ' 2>/dev/null');
}
// stop: what a job cut short by the bot's own stop leaves behind (a file)
function run(name, limit, work, done, stop) {
    state.jobs = state.jobs || {};
    if (state.jobs[name]) return false;
    let job = {over:false, stop}, end = (r) => {
        if (job.over) return;
        job.over = true;
        delete state.jobs[name];
        if (job.timer) job.timer.cancel();
        done(r);
    };
    job.task = uloop.task((pipe) => {
        let r = null;
        try { r = work(); } catch (e) { r = null; }
        pipe.send({r});
    }, (msg) => end(msg?.r), noInput);
    if (!job.task) return false;
    state.jobs[name] = job;
    job.timer = uloop.timer(limit * 1000, () => { finish(job.task); end(null); });
    return true;
}
// the bot stops: the tasks ended without an answer, their files removed (audit of r70)
function stopAll() {
    for (let name, job in (state.jobs || {})) {
        job.over = true;
        if (job.timer) job.timer.cancel();
        finish(job.task);
        if (job.stop) job.stop();
    }
    state.jobs = {};
}
// the engine asked from inside a job: a connection of its own, as patient as the call needs (the bot's own gives up in 5 s)
function ask(method, args, seconds) {
    let b = ubus.connect(UBUS_SOCKET, seconds), r = null;
    if (!b) return null;
    try { r = b.call('medvemodem', method, args); } catch (e) { r = null; }
    b.disconnect();
    return type(r) == 'object' ? r : null;
}

export { ask, busy, run, stopAll };
