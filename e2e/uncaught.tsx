// What a crash reporter sees: ErrorUtils' global handler, given an error nobody
// caught. It has to be the error that was thrown, not a description of one.
import React from 'react';
import {AppRegistry, Text} from 'react-native';
import {nameOf} from './errors';

// React Native's globals, declared here for the reason raf.tsx declares its own.
declare const ErrorUtils: {
  setGlobalHandler(handler: (error: unknown, isFatal?: boolean) => void): void;
};
declare function requestAnimationFrame(callback: () => void): number;

let source = 'timer';

ErrorUtils.setGlobalHandler((error, isFatal) => {
  // Outside the message, which is where the bug this is for had put the stack.
  const stack = error instanceof Error ? (error.stack ?? '').replace(error.message, '') : '';
  console.log(
    `uncaught ${source}: ${nameOf(error)} fatal=${isFatal} ` +
      `stack=${/:\d+:\d+\)?$/m.test(stack)} ${String(error)}`,
  );
});

function explode() {
  (undefined as unknown as {title: () => void}).title();
}

setTimeout(explode, 300);
// A second way into JavaScript, which is a second catch in React Native.
setTimeout(() => {
  source = 'frame';
  requestAnimationFrame(explode);
}, 800);

function App() {
  return <Text>two errors nobody catches</Text>;
}
AppRegistry.registerComponent('BasaltUncaught', () => App);
