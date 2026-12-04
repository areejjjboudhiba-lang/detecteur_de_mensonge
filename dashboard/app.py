import argparse
import csv
import io
import json
import os
import random
import threading
import time
from collections import deque
from flask import Flask, Response, jsonify, request, send_from_directory, stream_with_context
BASE_DIR = os.path.dirname(os.path.abspath(__file__))
app = Flask(__name__)
cond = threading.Condition()
version = 0
latest = None
last_seen = 0.0
history = deque(maxlen=900)
pending_cmd = None
session = None
open_question = None
timers = {}
DEMO = False
demo_stress = False
VALID_STATES = {'CALIBRATION', 'CALME', 'STRESS', 'MENSONGE'}
VALID_VERDICTS = {'VERITE', 'MENSONGE', 'INCERTAIN'}

def bump():
    global version
    version += 1
    cond.notify_all()

def public_question(q):
    return {k: v for k, v in q.items() if not k.startswith('_')}

def public_session():
    if session is None:
        return None
    s = {k: v for k, v in session.items() if k != 'questions'}
    s['questions'] = [public_question(q) for q in session['questions']]
    return s

def snapshot():
    return {'sample': latest, 'server_time': time.time(), 'session': public_session()}

def ingest(d):
    global latest, last_seen
    try:
        base = d.get('base') or {}
        rec = {'device': str(d.get('device', 'esp32'))[:40], 'ts': time.time(), 'bpm': round(float(d['bpm']), 1), 'gsr': round(float(d['gsr']), 2), 'resp': round(float(d['resp']), 1), 'score': round(max(0.0, min(100.0, float(d.get('score', d.get('probability', 0))))), 1), 'state': str(d.get('state', 'CALME')).upper(), 'base': {k: float(base[k]) for k in ('bpm', 'gsr', 'resp') if k in base}}
    except (KeyError, TypeError, ValueError, AttributeError):
        return None
    if rec['state'] not in VALID_STATES:
        rec['state'] = 'CALME'
    with cond:
        latest = rec
        last_seen = rec['ts']
        history.append(rec)
        if open_question is not None and rec['state'] != 'CALIBRATION':
            open_question['_scores'].append(rec['score'])
            if rec['state'] == 'MENSONGE':
                open_question['_lie'] += 1
        bump()
    return rec

def compute_verdict(scores, lie_count):
    if not scores:
        return ('SANS_DONNEES', 0.0, 0.0, 0.0)
    avg = sum(scores) / len(scores)
    peak = max(scores)
    ratio = lie_count / len(scores)
    if ratio >= 0.4 or avg >= 45:
        verdict = 'MENSONGE'
    elif avg >= 28 or peak >= 55:
        verdict = 'INCERTAIN'
    else:
        verdict = 'VERITE'
    return (verdict, round(avg, 1), round(peak, 1), round(ratio, 2))

def _close_locked(q):
    global open_question
    verdict, avg, peak, ratio = compute_verdict(q['_scores'], q['_lie'])
    q.update(status='TERMINEE', t_end=time.time(), verdict=verdict, avg=avg, peak=peak, lie_ratio=ratio, samples=len(q['_scores']))
    t = timers.pop(q['id'], None)
    if t:
        t.cancel()
    if open_question is q:
        open_question = None
    bump()

def _close_by_timer(qid):
    with cond:
        if open_question is not None and open_question['id'] == qid:
            _close_locked(open_question)

@app.get('/')
def index():
    static_dir = os.path.join(BASE_DIR, 'static')
    if os.path.exists(os.path.join(static_dir, 'index.html')):
        return send_from_directory(static_dir, 'index.html')
    return send_from_directory(BASE_DIR, 'index.html')

@app.before_request
def _preflight():
    if request.method == 'OPTIONS':
        return Response(status=204)

@app.after_request
def _cors(resp):
    resp.headers['Access-Control-Allow-Origin'] = '*'
    resp.headers['Access-Control-Allow-Headers'] = 'Content-Type, ngrok-skip-browser-warning'
    resp.headers['Access-Control-Allow-Methods'] = 'GET, POST, OPTIONS'
    return resp

@app.get('/api/health')
def health():
    with cond:
        online = time.time() - last_seen < 4 if last_seen else False
    return jsonify(ok=True, device_online=online, demo=DEMO)

@app.get('/api/config')
def config():
    return jsonify(demo=DEMO)

@app.get('/api/history')
def api_history():
    n = max(1, min(int(request.args.get('n', 60)), 900))
    with cond:
        data = list(history)[-n:]
    return jsonify(samples=data)

@app.post('/api/data')
def api_data():
    global pending_cmd
    rec = ingest(request.get_json(silent=True))
    if rec is None:
        return (jsonify(ok=False, error='payload invalide'), 400)
    with cond:
        cmd, pending_cmd = (pending_cmd, None)
    return jsonify(ok=True, cmd=cmd)

@app.post('/api/calibrate')
def api_calibrate():
    global pending_cmd
    with cond:
        pending_cmd = 'calibrate'
    return jsonify(ok=True)

@app.get('/api/stream')
def api_stream():

    @stream_with_context
    def gen():
        last = -1
        while True:
            with cond:
                if version == last:
                    cond.wait(timeout=15)
                v = version
                payload = snapshot() if v != last else None
            if payload is None:
                yield ': ping\n\n'
                continue
            last = v
            yield ('data: %s\n\n' % json.dumps(payload))
    resp = Response(gen(), mimetype='text/event-stream')
    resp.headers['Cache-Control'] = 'no-cache'
    resp.headers['X-Accel-Buffering'] = 'no'
    return resp

@app.post('/api/session/start')
def session_start():
    global session
    body = request.get_json(silent=True) or {}
    subject = str(body.get('subject', '')).strip()[:60] or 'Sujet anonyme'
    with cond:
        if open_question is not None:
            _close_locked(open_question)
        session = {'id': int(time.time()), 'subject': subject, 'active': True, 'started': time.time(), 'ended': None, 'questions': []}
        bump()
        out = public_session()
    return jsonify(ok=True, session=out)

@app.post('/api/session/stop')
def session_stop():
    with cond:
        if session is None or not session['active']:
            return (jsonify(ok=False, error='aucune session active'), 400)
        if open_question is not None:
            _close_locked(open_question)
        session['active'] = False
        session['ended'] = time.time()
        bump()
        out = public_session()
    return jsonify(ok=True, session=out)

@app.post('/api/question/start')
def question_start():
    global open_question
    body = request.get_json(silent=True) or {}
    text = str(body.get('text', '')).strip()[:200]
    try:
        window = max(3, min(int(body.get('window', 10)), 60))
    except (TypeError, ValueError):
        window = 10
    if not text:
        return (jsonify(ok=False, error='question vide'), 400)
    with cond:
        if session is None or not session['active']:
            return (jsonify(ok=False, error='demarrez une session'), 400)
        if open_question is not None:
            _close_locked(open_question)
        q = {'id': len(session['questions']) + 1, 'text': text, 't_start': time.time(), 't_end': None, 'window': window, 'status': 'EN_COURS', 'verdict': None, 'avg': None, 'peak': None, 'lie_ratio': None, 'samples': 0, 'manual': False, '_scores': [], '_lie': 0}
        session['questions'].append(q)
        open_question = q
        t = threading.Timer(window, _close_by_timer, args=(q['id'],))
        t.daemon = True
        timers[q['id']] = t
        t.start()
        bump()
    return jsonify(ok=True, id=q['id'])

@app.post('/api/question/stop')
def question_stop():
    with cond:
        if open_question is None:
            return (jsonify(ok=False, error='aucune question en cours'), 400)
        _close_locked(open_question)
    return jsonify(ok=True)

@app.post('/api/question/<int:qid>/override')
def question_override(qid):
    verdict = str((request.get_json(silent=True) or {}).get('verdict', '')).upper()
    if verdict not in VALID_VERDICTS:
        return (jsonify(ok=False, error='verdict invalide'), 400)
    with cond:
        if session is None:
            return (jsonify(ok=False, error='aucune session'), 400)
        for q in session['questions']:
            if q['id'] == qid and q['status'] == 'TERMINEE':
                q['verdict'] = verdict
                q['manual'] = True
                bump()
                return jsonify(ok=True)
    return (jsonify(ok=False, error='question introuvable'), 404)

@app.get('/api/session/export.csv')
def session_export():
    with cond:
        s = public_session()
    if s is None:
        return (jsonify(ok=False, error='aucune session'), 404)
    out = io.StringIO()
    w = csv.writer(out, delimiter=';')
    w.writerow(['Session', s['subject']])
    w.writerow(['N', 'Question', 'Heure', 'Duree (s)', 'Score moyen', 'Score max', 'Part Mensonge', 'Verdict', 'Correction manuelle'])
    for q in s['questions']:
        dur = round((q['t_end'] or time.time()) - q['t_start'], 1)
        w.writerow([q['id'], q['text'], time.strftime('%H:%M:%S', time.localtime(q['t_start'])), dur, q['avg'], q['peak'], q['lie_ratio'], q['verdict'], 'oui' if q['manual'] else 'non'])
    data = '\ufeff' + out.getvalue()
    return Response(data, mimetype='text/csv; charset=utf-8', headers={'Content-Disposition': 'attachment; filename="session_%s.csv"' % s['id']})

@app.post('/api/demo/stress')
def api_demo_stress():
    global demo_stress
    if not DEMO:
        return (jsonify(ok=False, error='mode demo inactif'), 400)
    demo_stress = bool((request.get_json(silent=True) or {}).get('on'))
    return jsonify(ok=True, on=demo_stress)

def _zn(z):
    return min(1.0, max(0.0, (z - 1.0) / 3.0))

def demo_loop():
    global pending_cmd
    base = {'bpm': 72.0, 'gsr': 5.0, 'resp': 14.0}
    cur = dict(base)
    calib_until = time.time() + 10
    score, state = (0.0, 'CALIBRATION')
    while True:
        time.sleep(1)
        with cond:
            cmd, pending_cmd = (pending_cmd, None)
        if cmd == 'calibrate':
            calib_until, score, state = (time.time() + 10, 0.0, 'CALIBRATION')
        tgt = {'bpm': 98.0, 'gsr': 9.5, 'resp': 22.0} if demo_stress else base
        for k in cur:
            cur[k] += 0.35 * (tgt[k] - cur[k])
        vals = {'bpm': cur['bpm'] + random.gauss(0, 1.0), 'gsr': cur['gsr'] + random.gauss(0, 0.12), 'resp': cur['resp'] + random.gauss(0, 0.4)}
        if time.time() < calib_until:
            state = 'CALIBRATION'
        else:
            zb = (vals['bpm'] - base['bpm']) / 4.0
            zg = (vals['gsr'] - base['gsr']) / 0.5
            zr = abs(vals['resp'] - base['resp']) / 1.5
            inst = 100 * (0.4 * _zn(zb) + 0.4 * _zn(zg) + 0.2 * _zn(zr))
            score = 0.6 * score + 0.4 * inst
            if state == 'MENSONGE':
                if score < 45:
                    state = 'STRESS' if score >= 30 else 'CALME'
            elif state == 'STRESS':
                if score >= 55:
                    state = 'MENSONGE'
                elif score < 22:
                    state = 'CALME'
            else:
                state = 'MENSONGE' if score >= 55 else 'STRESS' if score >= 30 else 'CALME'
        ingest({'device': 'demo-sim', 'bpm': vals['bpm'], 'gsr': vals['gsr'], 'resp': vals['resp'], 'score': score, 'state': state, 'base': base})
if __name__ == '__main__':
    ap = argparse.ArgumentParser(description='Backend polygraphe IoT')
    ap.add_argument('--demo', action='store_true', help="simulateur a la place de l'ESP32")
    ap.add_argument('--host', default='0.0.0.0')
    ap.add_argument('--port', type=int, default=5000)
    args = ap.parse_args()
    DEMO = args.demo
    if DEMO:
        threading.Thread(target=demo_loop, daemon=True).start()
        print('>> Mode DEMO actif : donnees simulees')
    print('>> Dashboard : http://localhost:%d' % args.port)
    app.run(host=args.host, port=args.port, threaded=True, debug=False)
