// The thread manager of the tests that run PageAgent's key and text methods: a task runs in a turn of its own.
// `TASK_HELPER` is the method of the agent that sends in such a task, taken out of PageAgent.js with the ones under test.

import fs from 'node:fs';

const source = fs.readFileSync(new URL('../content/PageAgent.js', import.meta.url), 'utf8');
const at = source.indexOf('  _inATaskOfItsOwn(send) {');
const end = source.indexOf('\n  }\n', at);

// A source without the method (the code as it was) gives an empty one, so that the tests fail on what they assert.
export const TASK_HELPER = at < 0 ? '  _noTask() {}' : source.slice(at, end) + '\n  }';
export const Services = {tm: {dispatchToMainThread: task => { setImmediate(task); }}};

// A thread manager whose tasks the test runs one at a time, for what must happen inside ONE task.
export function manualTasks() {
  const tasks = [];
  return {
    tasks,
    Services: {tm: {dispatchToMainThread: task => { tasks.push(task); }}},
    runOne: () => tasks.shift()(),
  };
}
