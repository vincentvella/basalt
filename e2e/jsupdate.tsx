/**
 * The app a JavaScript update replaces.
 *
 * It shows which bundle is running. The scenario bundles it once, then makes
 * the update by swapping the marker below in a copy, so the two bundles differ
 * in exactly the text a scenario reads.
 *
 * @format
 */

'use strict';

import * as React from 'react';
import {AppRegistry, StyleSheet, Text, View} from 'react-native';

// Replaced in the update's copy of the bundle; keep it a plain string literal.
const RUNNING = 'running the shipped bundle';

const styles = StyleSheet.create({
  page: {flex: 1, backgroundColor: '#11131a', padding: 24},
  line: {color: '#f7f8fa', fontSize: 17, height: 24},
});

function App() {
  return (
    <View style={styles.page}>
      <Text style={styles.line}>{RUNNING}</Text>
    </View>
  );
}

AppRegistry.registerComponent('BasaltJsUpdate', () => App);
