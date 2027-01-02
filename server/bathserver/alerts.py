"""Messages to your phone about what the ESP32 can't tell you itself.

The ESP32 reports a hold, a locked heater and everything else that is urgent in the bath, also
without this server. Here it is about the ESP32 being silent, lost readings and the end of a recipe.

Every alert is written into the database first and sent from there. So it isn't forgotten without
internet, and not repeated after a restart of the server.
"""

import json
import logging
import time
from urllib.error import HTTPError, URLError
from urllib.request import Request, urlopen

NTFY = 'https://ntfy.sh/'
SILENT_S = 5 * 60
CHECK_S = 10
ASLEEP_S = 60  # a longer pause between two checks means that this computer was asleep
RETRY_S = 60
TOO_OLD_S = 24 * 3600  # nobody needs to hear about it on the phone any more

say = logging.getLogger('bathserver')


def _duration(seconds):
    minutes = round(seconds / 60)
    return f'{minutes} minutes' if minutes < 120 else f'{round(minutes / 60)} hours'


def _time(seconds):
    return time.strftime('%H:%M', time.localtime(seconds))


class Watch:
    """Looks for something to tell."""

    def __init__(self, store, collector, live, clock=time.time):
        self._store = store
        self._collector = collector
        self._live = live
        self._clock = clock
        self._awake_since = None
        self._checked = None

    def collect(self):
        now = self._clock()
        # After a start or a sleep, the ESP32 gets its full time to answer.
        if self._checked is None or not 0 <= now - self._checked <= ASLEEP_S:
            self._awake_since = now
        self._checked = now
        self._check_silence(now)
        self._check_lost(now)
        self._check_end(now)
        return CHECK_S

    def _check_silence(self, now):
        last = self._collector.last_answer
        reported = self._store.silent_since()
        if reported is not None:
            if last is not None and last > reported:
                text = f'It was silent for {_duration(last - reported)}.'
                self._store.add_alert('answers', str(last), now, 'The log is collected again', text)
            return
        since = max(last or 0, self._awake_since)
        if now - since < SILENT_S:
            return
        run = self._store.present_run()
        if self._collector.problem and not self._collector.reached:
            title = "The ESP32 doesn't answer"
            text = f'No answer since {_time(since)}: {self._collector.problem}.'
        else:
            title = "The log isn't being collected"
            reason = self._collector.problem or "see the server's output"
            text = f'Nothing was stored since {_time(since)}: {reason}.'
        if run:
            text += f' {_name(run)} was going on.'
        self._store.add_alert('silent', str(since), now, title, text, since, urgent=bool(run))

    def _check_lost(self, now):
        for gap in self._store.untold_losses():
            text = f'{gap["count"]} log entries were overwritten before the server collected them'
            if gap['start'] and gap['end']:
                text += f', between {_time(gap["start"])} and {_time(gap["end"])}'
            text += '. A run is not affected, but its curves have a hole there.'
            self._store.add_alert('lost', gap['key'], now, 'Readings were lost', text)

    def _check_end(self, now):
        state = self._live.state()
        status = state['status']
        if state['problem'] or not status or not status.get('run'):
            return
        run = status['run']
        if not 0 < run['end_s'] <= run['time_s']:
            return
        stored = self._store.present_run()
        if stored is None or stored['number'] != run['number']:
            return  # its entries come in a moment
        text = (
            f'{_name(stored)} has reached the end of its recipe. '
            f'The bath stays at {status["target"]:.1f} °C until you end the run.'
        )
        self._store.add_alert('finished', str(stored['id']), now, 'The recipe is finished', text)


def _name(run):
    return f'Run {run["number"]}' + (f' ({run["name"]})' if run['name'] else '')


class Sender:
    """Sends what Watch has written down, the oldest first."""

    def __init__(self, store, channel, clock=time.time, post=None):
        self._store = store
        self._channel = channel
        self._clock = clock
        self._post = post or _post
        self.problem = ''  # empty if the last one was sent

    def collect(self):
        if not self._channel:
            return RETRY_S
        now = self._clock()
        for alert in self._store.unsent_alerts(now - TOO_OLD_S):
            text = alert['text']
            if now - alert['time'] >= 120:
                text += f' (This was {_duration(now - alert["time"])} ago.)'
            if not self._send(alert['title'], text, alert['urgent']):
                return RETRY_S
            self._store.alert_sent(alert['id'], now)
        return CHECK_S

    def test(self):
        """Returns why it didn't work, or an empty text."""
        if not self._channel:
            return 'bath.toml has no ntfy_channel'
        self._send('Test', 'Alerts from the log server arrive here.', False)
        return self.problem

    def state(self):
        return {'configured': bool(self._channel), 'problem': self.problem}

    def _send(self, title, text, urgent):
        try:
            self._post(
                {
                    'topic': self._channel,
                    'title': title,
                    'message': text,
                    'priority': 5 if urgent else 3,
                }
            )
            self.problem = ''
        except (OSError, ValueError) as error:
            self.problem = str(error)
            say.warning('Sending an alert failed: %s', error)
        return not self.problem


def _post(message):
    request = Request(NTFY, json.dumps(message).encode(), {'Content-Type': 'application/json'})
    try:
        with urlopen(request, timeout=10):
            pass
    except HTTPError as error:
        raise OSError(f'ntfy.sh refused it with code {error.code}') from error
    except URLError as error:
        raise OSError(f'no answer from ntfy.sh ({error.reason})') from error
