import json
import random
import sys
import time
import urllib.request
calm_s = int(sys.argv[1]) if len(sys.argv) > 1 else 20
stress_s = int(sys.argv[2]) if len(sys.argv) > 2 else 20
URL = sys.argv[3] if len(sys.argv) > 3 else 'http://localhost:5000/api/data'
BASE = {'bpm': 72.0, 'gsr': 5.0, 'resp': 14.0}

def zn(z):
    return min(1.0, max(0.0, (z - 1.0) / 3.0))

def send(vals, score, state):
    body = json.dumps({'device': 'SIM', 'bpm': round(vals['bpm'], 1), 'gsr': round(vals['gsr'], 2), 'resp': round(vals['resp'], 1), 'score': round(score, 1), 'state': state, 'base': BASE}).encode()
    req = urllib.request.Request(URL, body, {'Content-Type': 'application/json'})
    out = json.loads(urllib.request.urlopen(req, timeout=3).read() or b'{}')
    return out.get('cmd')

def values(target, cur):
    for k in cur:
        cur[k] += 0.35 * (target[k] - cur[k])
    return {'bpm': cur['bpm'] + random.gauss(0, 1.0), 'gsr': cur['gsr'] + random.gauss(0, 0.12), 'resp': cur['resp'] + random.gauss(0, 0.4)}

def calibrate(cur):
    print('Calibration (10 s)')
    n = 0
    while n < 10:
        n += 1
        if send(values(BASE, cur), 0, 'CALIBRATION') == 'calibrate':
            n = 0
        time.sleep(1)
print('Simulation lancee (Ctrl+C pour arreter)')
cur = dict(BASE)
score, state = (0.0, 'CALME')
calibrate(cur)
phases = (('CALME', calm_s, BASE), ('STRESS', stress_s, {'bpm': 98.0, 'gsr': 9.5, 'resp': 22.0}))
try:
    while True:
        for label, dur, target in phases:
            print('Phase', label, dur, 's')
            for _ in range(dur):
                v = values(target, cur)
                inst = 100 * (0.4 * zn((v['bpm'] - BASE['bpm']) / 4.0) + 0.4 * zn((v['gsr'] - BASE['gsr']) / 0.5) + 0.2 * zn(abs(v['resp'] - BASE['resp']) / 1.5))
                score = 0.6 * score + 0.4 * inst
                state = 'MENSONGE' if score >= 55 else 'STRESS' if score >= 30 else 'CALME'
                if send(v, score, state) == 'calibrate':
                    calibrate(cur)
                    score = 0.0
                time.sleep(1)
except KeyboardInterrupt:
    print('Arret.')
