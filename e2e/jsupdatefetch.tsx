/**
 * An app that checks for a JavaScript update at launch and fetches it.
 *
 * It prints what it was told, so a scenario can read it: which version of the
 * bundle is running, what the check answered, and whether the fetch staged the
 * update or why not. The scenario makes the update by swapping VERSION in a copy
 * of this bundle, so a relaunch that runs it says so.
 *
 * @format
 */

'use strict';

import * as React from 'react';
import {AppRegistry, StyleSheet, Text, View} from 'react-native';
import {checkForUpdate, fetchUpdate} from 'basalt-updates';

// Replaced in the update's copy of the bundle; keep it a plain string literal.
const VERSION = 'version: shipped';

const styles = StyleSheet.create({
  page: {flex: 1, backgroundColor: '#11131a', padding: 24},
  line: {color: '#f7f8fa', fontSize: 15, height: 22},
});

function App() {
  const [lines, setLines] = React.useState<string[]>([VERSION]);
  React.useEffect(() => {
    const say = (line: string) => setLines(all => [...all, line]);
    (async () => {
      try {
        const check = await checkForUpdate();
        if (!check.available) {
          say(`check: ${check.reason}`);
          return;
        }
        say(`check: available ${check.update.id}`);
        const staged = await fetchUpdate();
        say(`fetch: staged ${staged.id}`);
      } catch (error) {
        say(`error: ${error instanceof Error ? error.message : String(error)}`);
      }
    })();
  }, []);
  return (
    <View style={styles.page}>
      {lines.map(line => (
        <Text key={line} style={styles.line}>
          {line}
        </Text>
      ))}
    </View>
  );
}

AppRegistry.registerComponent('BasaltJsUpdateFetch', () => App);
