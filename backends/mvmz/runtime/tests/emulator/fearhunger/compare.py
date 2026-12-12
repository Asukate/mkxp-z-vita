"""Check workload and gameplay evidence before comparing [fh] phase timings."""
import argparse
import re
from pathlib import Path

def fields(s):
    return dict(re.findall(r'(\w+)=([^\s]*)', s))

def menu_route(find, path, status):
    """Verify each return to the original map, including both submenu visits."""
    if status.get("game") != "1" or status.get("menus") != "16":
        raise ValueError("wrong menu fixture")
    if find("armed ") != ["armed #59 map 11 menu loop"]:
        raise ValueError("missing menu driver")
    returns = [fields(line) for line in find("menu11 returned ")]
    order = [line.split()[1] for line in find("menu ")]
    route = ["Scene_Map", "Scene_Menu", "Scene_Item", "Scene_Menu",
             "Scene_Skill", "Scene_Menu", "Scene_Map"]
    if order != route * 8 or len(returns) != 8:
        raise ValueError("incomplete menu sequence")
    phases = [line for line in find("phase menu11_")]
    if len(phases) != 8:
        raise ValueError("missing menu timing")
    records, signatures = {}, {}
    for i, (line, ret) in enumerate(zip(phases, returns), 1):
        key = "menu11_" + str(i)
        if line.split()[1] != key or ret["cycle"] != str(i) or ret["map"] != "11" or int(ret["visits"]) != 2*i:
            raise ValueError("menu cycle mismatch")
        r = records[key] = fields(line)
        if r["scene"] != "Scene_Map" or not r["pos"].startswith("11:") or r["pos"] != r["from"]:
            raise ValueError("left the test position")
        if int(r["frames"]) <= 0 or abs(float(r["fps"]) - 1000*int(r["frames"])/int(r["ms"])) > .25:
            raise ValueError("invalid frame count")
        signatures[key] = (r["pos"], r["hp"], ret["snapshots"], ret["screenReads"])
    print(f'{path} map 11, 8 cycles, 16 visits, {returns[-1]["snapshots"]} snapshots')
    return records, signatures


def analyze(path):
    if path.is_dir():
        path=path/('runtime.log' if (path/'runtime.log').is_file() else 'console.log')
    text=path.read_text(errors='replace')
    lines=[line.partition('[fh] ')[2] for line in text.splitlines() if '[fh] ' in line]
    find=lambda key:[s for s in lines if s.startswith(key)]
    complete=find('COMPLETE ')
    if len(complete)!=1:
        raise ValueError(f'{path} has {len(complete)} completion lines')
    # Chromium can finish its current update after logging COMPLETE.
    lines=lines[:lines.index(complete[0])+1]
    status=fields(complete[0])
    if status.get('status')!='OK':
        raise ValueError(f'{path} {complete[0]}')
    if '[UNCAUGHT]' in text or '[jsbridge] script error' in text:
        print(f'NOTE {path} includes plugin errors. Inspect the logs for parity before interpreting results.')
    if status.get("troop") == "0":
        return menu_route(find, path, status)
    if find("armed ") != ["armed MV input v3"]:
        raise ValueError("expected the seeded v3 driver")
    game=int(status['game'])
    if game not in (1, 2):
        raise ValueError("wrong game")
    troop={1:135,2:219}[game]
    if int(status['troop'])!=troop:
        raise ValueError('wrong boss')
    phase_lines=find('phase ')
    records={s.split()[1]:fields(s) for s in phase_lines}
    m1,m2=(5,80) if game==1 else (14,39)
    expected=[f'transfer_m{m1}',f'still_m{m1}',f'walk_m{m1}','menu_full',f'transfer_m{m2}',f'still_m{m2}',f'walk_m{m2}',f'battle_entry_{troop}',f'battle_{troop}']
    if [s.split()[1] for s in phase_lines]!=expected:
        raise ValueError('wrong phase sequence')
    signatures={}
    for name,r in records.items():
        isfight=name.startswith('battle_')
        if isfight and (r['scene']!='Scene_Battle' or r['pos'].split(':')[0]!=str(m2)):
            raise ValueError(f'{name} wrong scene or map')
        if not isfight and (r['scene']!='Scene_Map' or r['pos'].split(':')[0]!=str(m1 if name=='menu_full' else int(name.split('_m')[-1]))):
            raise ValueError(f'{name} scene mismatch')
        if name.startswith('walk_') and int(r['steps'])<4:
            raise ValueError(f'{name} no movement')
        if not name.startswith(('transfer_', 'battle_entry_')) and (not int(r['frames']) or not int(r['updates'])):
            raise ValueError(f'{name} no drawing')
        if abs(float(r['fps'])-1000*int(r['frames'])/int(r['ms']))>0.25:
            raise ValueError(f'{name} frame count mismatch')
        flags=['scene','from','pos','steps','hp']
        if name.startswith(('walk_', 'still_')) or name==f'battle_{troop}':
            flags.append('updates')
        signatures[name]=tuple(r[k] for k in flags)
    if [s.split()[1] for s in find('menu ')]!=['Scene_Map','Scene_Menu','Scene_Item','Scene_Menu','Scene_Skill','Scene_Menu','Scene_Map']:
        raise ValueError('menu route incomplete')
    actions=find('action ')
    if not all(int(status.get(k,0))>0 for k in ('actorActions','foeActions','targets','impacts')) or not all(any(f' {p}' in s for s in actions) for p in ('P','E')):
        raise ValueError('missing battle actions')
    if any(' rng=' not in a for a in actions): raise ValueError('missing RNG counters')
    if len(actions)!=min(16,int(status['actorActions'])+int(status['foeActions'])):
        raise ValueError('action count mismatch')
    if len(find('fixture '))!=1 or int(status['menus'])!=2 or int(status['walked'])!=sum(int(r['steps']) for n,r in records.items() if n.startswith('walk_')):
        raise ValueError('inconsistent fixture, step count, or menu count')
    signatures['driver']=find('armed ')
    signatures['actions']=actions
    signatures['fixture']=find('fixture ')
    signatures['outcome']={k:v for k,v in status.items() if k!='ms'}
    print(f'{path} F&H{game} troop={troop} steps={status["walked"]} menus={status["menus"]} player/enemy actions={status["actorActions"]}/{status["foeActions"]} impacts={status["impacts"]}')
    return records, signatures

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('baseline',type=Path)
    p.add_argument('candidate',type=Path,nargs='?')
    a=p.parse_args()
    b,s=analyze(a.baseline)
    c,t=analyze(a.candidate) if a.candidate else (b,s)
    if b.keys() != c.keys(): raise ValueError('route mismatch')
    print('phase                 base FPS   now FPS  delta   now UPS   p95ms   p99ms    >20    >33  updateMs  renderMs')
    for name,r in b.items():
        if name not in c:continue
        d=c[name]
        print(f'{name:20} {r["fps"]:>9} {d["fps"]:>9} {float(d["fps"])-float(r["fps"]):+6.2f} {d["ups"]:>9} {d["p95"]:>7} {d["p99"]:>7} {d["gt20"]:>6} {d["gt33"]:>6} {d["jsUpdateMs"]:>9} {d["renderMs"]:>9}')
    bad=False
    for k in sorted(s.keys()|t.keys()):
        if s.get(k)!=t.get(k):
            bad=True
            print('DIFFER',k,s.get(k),t.get(k))
    if bad:raise ValueError('sampled state or action mismatch. Do not claim paired gains on mismatching phases.')
    print('Matched route signatures.' if a.candidate else 'Route checks passed.')

if __name__=='__main__':
    try:main()
    except (ValueError, KeyError, ZeroDivisionError, IndexError) as e:raise SystemExit('INVALID: '+str(e))
