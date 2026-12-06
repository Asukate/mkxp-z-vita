import json
import tempfile
import unittest
from pathlib import Path
from map_sweep import Driver, inventory, select_sweep_maps

class SweepTests(unittest.TestCase):
    def test_inventory_uses_bounded_incoming_and_excludes_orphans(self):
        with tempfile.TemporaryDirectory() as d:
            data = Path(d)/'data'; data.mkdir()
            (data/'MapInfos.json').write_text(json.dumps([None, {'name':'A'}, {'name':'B'}]))
            event = {'x':1,'y':1,'pages':[{'list':[
                {'code':201,'parameters':[0,2,999,999]},
                {'code':201,'parameters':[0,2,2,3]}]}]}
            for mid in (1,2,3):
                (data/f'Map{mid:03}.json').write_text(json.dumps({'width':4,'height':4,'events':[None,event]}))
            rows=inventory(d)
            self.assertEqual([r['map'] for r in rows],[1,2])
            self.assertEqual((rows[1]['x'],rows[1]['y'],rows[1]['landing']),(2,3,'incoming-transfer'))
            self.assertNotEqual((rows[0]['x'],rows[0]['y']),(1,1))

    def test_orphan_exclusion_requires_matching_game_and_map_hash(self):
        reviewed = '9bc13ff3e235ecd665aa34b6b53931f20e04e881d009ecdb3fdd8e439566257b'
        with tempfile.TemporaryDirectory() as d:
            data = Path(d)/'data'; data.mkdir()
            system = data/'System.json'
            system.write_text(json.dumps({'gameTitle': 'Look Outside'}))
            rows = [{'map': 19, 'sha256': reviewed}, {'map': 20, 'sha256': reviewed}]
            selected, excluded = select_sweep_maps(d, rows)
            self.assertEqual([x['map'] for x in selected], [20])
            self.assertEqual([x['map'] for x in excluded], [19])
            self.assertEqual(select_sweep_maps(d, rows, True), (rows, []))
            self.assertEqual(select_sweep_maps(d, [{'map': 19, 'sha256': 'changed'}])[1], [])
            system.write_text(json.dumps({'gameTitle': 'Different game'}))
            self.assertEqual(select_sweep_maps(d, rows), (rows, []))

    def test_stale_completion_cannot_acknowledge_next_map(self):
        with tempfile.TemporaryDirectory() as d:
            data=Path(d); plan=data/'plan.json'
            plan.write_text(json.dumps([{'map':2,'x':1,'y':1},{'map':3,'x':2,'y':2}]))
            driver=Driver(data,data,{'MAP_SWEEP_PLAN':str(plan),'LOOK_START':'continue'})
            driver.booted=True;driver.capture=lambda _:None
            state={'tick':1,'seq':0,'phase':'idle'}
            def write(): (data/'map_state.json').write_text(json.dumps(state))
            write();driver.step()
            self.assertEqual(driver.active['map'],2)
            state.update(seq=1,phase='complete');write();driver.step()
            self.assertEqual(len(driver.results),1)
            driver.step();self.assertEqual(driver.active['map'],3)
            driver.step();self.assertEqual(len(driver.results),1)
            state.update(seq=2,phase='redirected');write();driver.step();driver.step()
            self.assertTrue(driver.done)
            self.assertEqual(driver.results[1]['status'],'redirected')

if __name__=='__main__': unittest.main()
