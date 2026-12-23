#!/usr/bin/env python3
"""Integration tests of the production native launcher model and input state."""
import hashlib
import json
import os
import re
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import unittest
import zipfile

ROOT = Path(__file__).resolve().parent.parent
BINARY = Path(sys.argv.pop(1)).resolve() if len(sys.argv) > 1 else None
WORK = Path(sys.argv.pop(1)).resolve() if len(sys.argv) > 1 else None
if not BINARY or not WORK:
    raise SystemExit('usage: native-launcher.py HOST_BINARY WORK_DIR')
WORK.mkdir(parents=True, exist_ok=True)


def fnv(value):
    v = 14695981039346656037
    for c in value.encode():
        v = ((v ^ c) * 1099511628211) & ((1 << 64) - 1)
    return f'{v:016x}'


# The release this build calls itself, as release.h says.
_release = (ROOT/'src/native_launcher/release.h').read_text()
VERSION = re.search(r'#define HARDRPG_VERSION "([^"]+)"', _release).group(1)
VERSION_TAG = re.search(r'#define HARDRPG_VERSION_TAG "([^"]+)"', _release).group(1)


def next_tag(tag):
    """The tag one patch release after tag (v0.3.1-alpha -> v0.3.2-alpha)."""
    major, minor, patch, rest = re.match(r'v(\d+)\.(\d+)\.(\d+)(.*)', tag).groups()
    return f'v{major}.{minor}.{int(patch) + 1}{rest}'


# Key routes on the home screen, which opens on the first game.
SETTINGS = 'up,up,right,cross'          # toolbar, top bar, the gear
ABOUT = 'up,up,cross'                   # toolbar, top bar, About
GAME = 'triangle,down,down,down,cross'  # options menu, Game settings
RENAME = 'triangle,up,cross'            # options menu, Rename (its last row)
PLAY = 'cross,cross'                    # first Cross shows details, the second plays


class NativeLauncher(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.rtp_probe = WORK / 'native-rtp-cache'
        import shlex
        flags = shlex.split(subprocess.check_output(
            ['pkg-config', '--cflags', '--libs', 'physfs'], text=True))
        subprocess.check_call([os.environ.get('CXX', 'g++'), '-std=c++14', '-O2',
            '-I'+str(ROOT/'src'), str(ROOT/'tests/native-rtp-cache.cpp'),
            str(ROOT/'src/native_launcher/model.cpp'), str(ROOT/'src/native_launcher/i18n.cpp'), '-Wl,--wrap=PHYSFS_mount', '-Wl,--wrap=PHYSFS_mountIo',
            *flags, '-o', str(cls.rtp_probe)])

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='native-test-', dir=WORK)
        self.storage = Path(self.temp.name)
        self.root = self.storage / 'hardrpg'
        self.call([])
        self.games = self.root / 'games'

    def tearDown(self):
        self.temp.cleanup()

    def run_binary(self, *args):
        output = subprocess.check_output([str(BINARY), '--root', str(self.root),
            '--storage', str(self.storage) + '/', '--font', str(ROOT / 'assets/liberation.ttf'),
            *map(str, args)], text=True)
        return json.loads(output)

    def call(self, commands):
        script = self.storage / 'commands.json'
        script.write_text(json.dumps(commands))
        return self.run_binary('--commands', script)

    def cmd(self, op, path=None, **kwargs):
        c = {'op': op, **kwargs}
        if path is not None:
            c['path'] = str(path)
        return self.call([c])[0]

    def game(self, path, version=3, title='Fixture', rtp=''):
        path.mkdir(parents=True, exist_ok=True)
        (path / 'Game.ini').write_text(f'[Game]\nTitle={title}\nLibrary=RGSS{version}01.dll\nRTP={rtp}\n')
        (path / 'payload.bin').write_bytes(b'data' * 70000)
        return path

    def zip(self, path, inner='Wrapper', rtp='', version=3):
        path.parent.mkdir(parents=True, exist_ok=True)
        prefix = inner + '/' if inner else ''
        with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED) as z:
            z.writestr(prefix + 'Game.ini', f'[Game]\nTitle=ZIP game\nLibrary=RGSS{version}01.dll\nRTP={rtp}\n')
            z.writestr(prefix + 'Data/test.bin', b'archive data' * 30000)
        return path

    def pack(self, path):
        (path / 'Graphics/System').mkdir(parents=True)
        (path / 'Audio/SE').mkdir(parents=True)
        (path / 'Graphics/System/Window.png').write_bytes(b'image')
        (path / 'Audio/SE/Cursor.ogg').write_bytes(b'sound')
        return path

    def ui(self, actions='', snapshot=None):
        args = ['--actions', actions]
        if snapshot:
            args.extend(['--snapshot', snapshot])
        return self.run_binary(*args)

    def to(self, name):
        """Keys moving home's focus to the named game."""
        return 'right,' * [e['name'] for e in self.ui()['homeEntries']].index(name)

    def lcf_game(self, path, title='LCF game'):
        path.mkdir(parents=True, exist_ok=True)
        (path/'RPG_RT.ldb').write_bytes(b'\x0bLcfDataBase\x00')
        (path/'RPG_RT.lmt').write_bytes(b'\x0aLcfMapTree\x00')
        (path/'RPG_RT.ini').write_text('[RPG_RT]\nGameTitle='+title+'\n')
        return path

    def test_lcf_games_share_library_and_launch_directly(self):
        self.game(self.games/'Ace',3,'Ace')
        old=self.lcf_game(self.games/'2003','Older game')
        refused=self.cmd('launch',old,runtime='missing')
        self.assertIn('runtime is missing',refused['error'])
        self.assertFalse((self.root/'selection.json').exists())
        listed=self.cmd('list')
        self.assertEqual([x['name'] for x in listed],['Ace','Older game'])
        self.assertEqual(listed[1]['backend'],'easyrpg')
        # From the carousel and from its game settings: the same EasyRPG handoff.
        # (Playing moves the game to the front, so find it again each time.)
        for route in [PLAY, GAME+',scroll:8,cross']:
            with self.subTest(route=route):
                state=self.ui(self.to('Older game')+route)
                self.assertTrue(state['launchRequested'])
                self.assertEqual(state['launchFormat'],4)
                selection=json.loads((self.root/'selection.json').read_text())
                self.assertEqual(selection['backend'],'easyrpg')
                self.assertNotIn('execName',selection)
                self.assertEqual(selection['project'],str(old))
                self.assertEqual(selection['save'],str(self.root/'saves/easyrpg'/fnv('2003')))
                self.assertEqual(selection['rtp'],[])
                self.assertNotIn('rgss',selection)
        # The fifth RTP row (2003) in its game settings, tapped once: focused, not opened.
        state=self.ui(self.to('Older game')+GAME+',scroll:4,cross,touch:220:380')
        self.assertEqual(state['rtpSelected'],4)
        self.assertFalse(state['browserOpen'])
        # Engine tabs: All, VX Ace, 2000/2003, then back to All.
        state=self.ui('r,r')
        self.assertEqual(state['engineFilter'],4)
        self.assertEqual([x['name'] for x in state['homeEntries']],['Older game'])
        self.assertEqual(len(self.ui('r,r,r')['homeEntries']),2)
        (old/'RPG_RT.lmt').unlink()
        self.assertIn('error',self.cmd('game',old))
    def test_loadexec_failure_clears_opening_overlay_and_allows_new_launch(self):
        self.lcf_game(self.games/'A', 'First')
        self.game(self.games/'B', 3, 'Second')
        failed = self.ui(PLAY+',loadexec-fail')
        self.assertFalse(failed['launchRequested'])
        self.assertEqual(failed['launchFormat'], 0)
        self.assertEqual(failed['launchingName'], '')
        self.assertEqual(failed['preparationLabel'], '')
        self.assertIn('0x8080201e', failed['message'])
        self.assertIn('app0:/easyrpg.self', failed['message'])
        self.assertTrue(failed['homeActive'])
        moved = self.ui(PLAY+',loadexec-fail,right')
        self.assertFalse(moved['launchRequested'])
        self.assertEqual(moved['launchingName'], '')
        again = self.ui(PLAY+',loadexec-fail,right,'+PLAY)
        self.assertTrue(again['launchRequested'])
        self.assertEqual(again['launchFormat'], 3)
        self.assertEqual(again['launchingName'], 'Second')
    def test_lcf_zip_external_save_identity_and_rtp(self):
        external=self.lcf_game(self.storage/'Outside game','External LCF')
        (external/'Save01.lsd').write_bytes(b'existing save')
        selection=self.cmd('launch',external)
        self.assertEqual(selection['source'],'external')
        self.assertEqual(selection['project'],str(external))
        self.assertEqual((external/'Save01.lsd').read_bytes(),b'existing save')
        saved=Path(selection['save'])/'Save01.lsd'
        self.assertEqual(saved.read_bytes(),b'existing save')
        saved.write_bytes(b'new progress')
        self.cmd('launch',external)
        self.assertEqual(saved.read_bytes(),b'new progress')
        archive=self.games/'Old.zip'
        with zipfile.ZipFile(archive,'w') as z:
            z.writestr('Wrapper/rPg_Rt.LDB',b'database')
            z.writestr('Wrapper/RPG_RT.lmt',b'tree')
            z.writestr('Wrapper/Save01.lsd',b'original save')
        self.assertEqual(self.cmd('list')[0]['backend'],'easyrpg')
        selection=self.cmd('launch',archive,kind='zip',inner='Wrapper')
        self.assertNotIn('execName',selection)
        cached=Path(selection['project'])
        self.assertEqual((cached/'Save01.lsd').read_bytes(),b'original save')
        self.assertEqual(selection['save'],str(self.root/'saves/easyrpg'/fnv('Old.zip!/Wrapper')))
        self.assertEqual(self.cmd('launch',archive,kind='zip',inner='Wrapper')['save'],selection['save'])
        pack=self.storage/'RTP2003'
        (pack/'System').mkdir(parents=True);(pack/'Music').mkdir()
        (pack/'System/Window.png').write_bytes(b'image')
        (pack/'Music/Title.mid').write_bytes(b'midi')
        self.assertTrue(self.cmd('set-rtp',pack,pack='2003'))
        self.assertEqual(self.cmd('launch',external)['rtp'],[dict(engine='2003',path=str(pack))])
        rtpzip=self.storage/'rtp2000.zip'
        with zipfile.ZipFile(rtpzip,'w') as z:
            z.writestr('Pack/System/Window.png',b'image')
            z.writestr('Pack/Music/Title.mid',b'midi')
        self.assertTrue(self.cmd('set-rtp',rtpzip,pack='2000'))
        picks=self.cmd('launch',external)['rtp']
        self.assertEqual(len(picks),2)
        self.assertTrue((Path(picks[0]['path'])/'System/Window.png').exists())

    def test_easyrpg_handoff_validates_and_preserves_paths(self):
        probe=WORK/'easyrpg-handoff'
        subprocess.check_call([os.environ.get('CXX','g++'),'-std=c++14',
            '-I'+str(ROOT/'src'),str(ROOT/'tests/easyrpg-handoff.cpp'),'-o',str(probe)])
        game=self.lcf_game(self.games/'LCF space & Unicode ñ')
        pick=self.cmd('launch',game)
        request=self.root/'selection.json'
        def check(value):
            request.write_text(json.dumps(value))
            return subprocess.run([str(probe),str(request),str(self.root),str(self.storage)+'/'],
                capture_output=True,text=True)
        result=check(pick)
        self.assertEqual(result.returncode,0,result.stderr)
        args=json.loads(result.stdout)
        self.assertEqual(args[2],str(game));self.assertEqual(args[4],pick['save'])
        custom = str(self.storage/'RTP; space ñ')
        both = [dict(engine='2000',path=custom), dict(engine='2003',path=str(self.storage/'2003'))]
        result=check({**pick,'rtp':both})
        self.assertEqual(result.returncode,0,result.stderr)
        self.assertEqual(json.loads(result.stdout)[5:],[
            '--hardrpg-rtp-2000',custom,'--hardrpg-rtp-2003',str(self.storage/'2003')])
        for invalid in [[dict(engine='XP',path=custom)],
                [dict(engine='2000',path='app0:/bad')], [dict(engine='2000')],
                [both[0],both[0]]]:
            self.assertNotEqual(check({**pick,'rtp':invalid}).returncode,0)
        for update in [dict(backend='mkxp-z'),dict(schema=2),dict(config='../bad'),
                dict(project=str(self.storage/'../escape')),dict(save=str(game)),
                dict(source='unknown'),dict(path='../escape'),dict(rtp=['app0:/data']),
                dict(rtp=['a','b','c'])]:
            self.assertNotEqual(check({**pick,**update}).returncode,0)
        request.write_text('x'*4097)
        self.assertNotEqual(subprocess.run([str(probe),str(request),str(self.root),
            str(self.storage)+'/'],capture_output=True).returncode,0)

    def pc98_game(self, path, title='Peret em Heru: For the Prisoners'):
        """A PC-98 fan release laid out like Peret em Heru: a Neko Project 21/W
        ini in UTF-16 naming the hard disk and font under game/."""
        (path/'game').mkdir(parents=True)
        (path/'game'/'Disk Image.hdi').write_bytes(b'\0'*4096)
        (path/'game'/'anex86.bmp').write_bytes(b'BM'+b'\0'*64)
        ini=('[NekoProject21]\r\nnp2title='+title+'\r\nHDfolder=\r\n'
             'HDD1FILE=game\\Disk Image.hdi\r\nfontfile=game\\anex86.bmp\r\n'
             'pc_model=VX\r\nclk_base=2457600\r\nclk_mult=32\r\nExMemory=7\r\n'
             'SNDboard=4\r\n[NP2 tool]\r\nWindposX=0\r\n')
        (path/'Game.ini').write_bytes(b'\xff\xfe'+ini.encode('utf-16-le'))
        (path/'Game.exe').write_bytes(b'MZ')
        return path

    def test_pc98_games_are_found_and_launch_the_np2kai_runtime(self):
        peret=self.pc98_game(self.games/'Peret em Heru - For the Prisoners')
        floppy=self.games/'Floppy only'; floppy.mkdir()
        (floppy/'disk1.d88').write_bytes(b'\0'*1024)
        two=self.games/'Two disks'; two.mkdir()
        (two/'a.fdi').write_bytes(b'\0'); (two/'b.fdi').write_bytes(b'\0')
        listed={x['name']:x for x in self.cmd('list')}
        self.assertEqual(sorted(listed),['Floppy only','Peret em Heru: For the Prisoners','Two disks/'])
        self.assertEqual(listed['Two disks/']['kind'],'folder') # two disks: no single game
        self.assertEqual(listed['Floppy only']['backend'],'np2kai')
        self.assertEqual(listed['Floppy only']['format'],7)
        refused=self.cmd('launch',peret,runtime='missing')
        self.assertIn('runtime is missing',refused['error'])
        pick=self.cmd('launch',peret)
        self.assertEqual(pick['backend'],'np2kai')
        self.assertEqual(pick['project'],str(peret))
        self.assertEqual(pick['disk'],'game/Disk Image.hdi')
        self.assertEqual(pick['font'],'game/anex86.bmp')
        self.assertEqual(pick['save'],str(self.root/'saves/np2kai'/fnv('Peret em Heru - For the Prisoners')))
        self.assertEqual(pick['options'],{'np2kai_model':'PC-9801VX','np2kai_clk_base':'2.4576 MHz',
            'np2kai_clk_mult':'32','np2kai_ExMemory':'7','np2kai_SNDboard':'PC9801-86'})
        self.assertEqual(json.loads((self.root/'selection.json').read_text()),pick)
        bare=self.cmd('launch',floppy)
        self.assertEqual((bare['disk'],bare['options']),('disk1.d88',{}))
        self.assertNotIn('font',bare)
        # Engine tabs: All, then PC-98.
        state=self.ui('r')
        self.assertEqual(state['engineFilter'],7)
        self.assertEqual(sorted(e['name'] for e in state['homeEntries']),
                         ['Floppy only','Peret em Heru: For the Prisoners','Two disks/'])
        # The runtime checks the request again.
        probe=WORK/'np2kai-handoff'
        subprocess.check_call([os.environ.get('CXX','g++'),'-std=c++14',
            '-I'+str(ROOT/'src'),str(ROOT/'tests/np2kai-handoff.cpp'),'-o',str(probe)])
        request=self.root/'selection.json'
        def check(value):
            request.write_text(json.dumps(value))
            return subprocess.run([str(probe),str(request),str(self.root),str(self.storage)+'/'],
                capture_output=True,text=True)
        result=check(pick)
        self.assertEqual(result.returncode,0,result.stderr)
        parsed=json.loads(result.stdout)
        self.assertEqual(parsed['disk'],str(peret/'game/Disk Image.hdi'))
        self.assertEqual(parsed['font'],str(peret/'game/anex86.bmp'))
        self.assertEqual(parsed['options']['np2kai_clk_mult'],'32')
        for update in [dict(backend='easyrpg'),dict(schema=2),dict(config='../bad'),
                dict(project='app0:/x'),dict(save=str(peret)),dict(disk='../escape.hdi'),
                dict(disk=''),dict(disk='/abs.hdi'),dict(font='a/../../b'),
                dict(options={'bad key':'1'}),dict(options={'np2kai_x':'a"b'}),
                dict(options={'other_x':'1'})]:
            with self.subTest(update=update):
                self.assertNotEqual(check({**pick,**update}).returncode,0)

    def fat12_image(self, path, tree, header=4096):
        """A PC-98 style disk image: a header, then a FAT12 floppy holding tree
        (name -> bytes, or name -> dict for a folder)."""
        bps, spf, nroot, total = 512, 9, 224, 2880
        img = bytearray(total * bps)
        img[0:11] = b'\xeb\x3c\x90NEC     '
        struct.pack_into('<HBHBHHBHHH', img, 11, bps, 1, 1, 2, nroot, total, 0xf0, spf, 18, 2)
        fat, data = [0xff0, 0xfff], (1 + 2 * spf) * bps + nroot * 32
        def alloc(content):
            first, n = len(fat), max(1, (len(content) + bps - 1) // bps)
            for i in range(n):
                fat.append(first + i + 1 if i < n - 1 else 0xfff)
                at = data + (first + i - 2) * bps
                chunk = content[i * bps:(i + 1) * bps]
                img[at:at + len(chunk)] = chunk
            return first
        def entry(name, attr, cluster, size):
            base, _, ext = name.partition('.')
            return (base.ljust(8) + ext.ljust(3)).encode() + bytes([attr]) + bytes(14) + struct.pack('<HI', cluster, size)
        def folder(d):
            out = b''
            for name, v in d.items():
                if isinstance(v, dict):
                    out += entry(name, 0x10, alloc(folder(v)), 0)
                else:
                    out += entry(name, 0x20, alloc(v) if v else 0, len(v))
            return out
        root = folder(tree)
        at = (1 + 2 * spf) * bps
        img[at:at + len(root)] = root
        table = bytearray(spf * bps)
        for i, v in enumerate(fat):
            o = i * 3 // 2
            if i & 1:
                table[o] |= (v << 4) & 0xf0; table[o + 1] = (v >> 4) & 0xff
            else:
                table[o] = v & 0xff; table[o + 1] |= (v >> 8) & 0x0f
        for k in range(2):
            img[(1 + k * spf) * bps:(1 + (k + 1) * spf) * bps] = table
        path.write_bytes(bytes(header) + bytes(img))

    def test_dante_games_run_natively_with_opendt(self):
        d2 = {'RPG.EXE': b'MZ', 'DAT_RPG': {'PLAYER.DAT': b'p' * 1200}, 'DAT_MAP': {'MAP000.DAT': b'm'}}
        imaged = self.games / 'Imaged'; imaged.mkdir(parents=True)
        self.fat12_image(imaged / 'game.hdi', {'AUTOEXEC.BAT': b'cd game', 'GAME': d2})
        folder = self.games / 'Folder game'; folder.mkdir()
        for name in ['PLAYER.DAT', 'MAPCHIP.DAT', 'PALET.DAT', 'RPG.EXE']:
            (folder / name).write_bytes(b'1')
        other = self.games / 'Other disk'; other.mkdir()
        self.fat12_image(other / 'disk.fdi', {'AUTOEXEC.BAT': b'game'})
        listed = {x['name']: x for x in self.cmd('list')}
        self.assertEqual(sorted(listed), ['Folder game', 'Imaged', 'Other disk'])
        self.assertTrue(all(x['format'] == 7 for x in listed.values()))
        pick = self.cmd('launch', imaged)
        self.assertEqual((pick['backend'], pick['disk'], pick['folder']), ('opendt', 'game.hdi', 'GAME'))
        self.assertEqual(pick['save'], str(self.root / 'saves/opendt' / fnv('Imaged')))
        self.assertEqual(json.loads((self.root / 'selection.json').read_text()), pick)
        plain = self.cmd('launch', folder)
        self.assertEqual((plain['backend'], plain['project']), ('opendt', str(folder)))
        self.assertNotIn('disk', plain)
        self.assertEqual(self.cmd('launch', other)['backend'], 'np2kai')
        self.assertIn('runtime is missing', self.cmd('launch', folder, runtime='missing')['error'])
        # Pressing play starts the program the request names, not the tab's engine.
        for game, program in [('Imaged', 'app0:/opendt.self'), ('Other disk', 'app0:/np2kai.self')]:
            state = self.ui(self.to(game) + PLAY)
            self.assertTrue(state['launchRequested'], game)
            self.assertEqual(state['launchExecutable'], program)
        # The runtime checks the request again.
        probe = WORK / 'opendt-handoff'
        subprocess.check_call([os.environ.get('CXX', 'g++'), '-std=c++14',
            '-I' + str(ROOT / 'src'), str(ROOT / 'tests/opendt-handoff.cpp'), '-o', str(probe)])
        request = self.root / 'selection.json'
        def check(value):
            request.write_text(json.dumps(value))
            return subprocess.run([str(probe), str(request), str(self.root), str(self.storage) + '/'],
                capture_output=True, text=True)
        for good in [pick, plain]:
            result = check(good)
            self.assertEqual(result.returncode, 0, result.stderr)
        parsed = json.loads(check(pick).stdout)
        self.assertEqual((parsed['disk'], parsed['folder']), (str(imaged / 'game.hdi'), 'GAME'))
        for update in [dict(backend='np2kai'), dict(schema=2), dict(config='../bad'),
                dict(project='app0:/x'), dict(save=str(imaged)), dict(disk='../escape.hdi'),
                dict(disk='/abs.hdi'), dict(folder='../x'), dict(folder='a\\b')]:
            with self.subTest(update=update):
                self.assertNotEqual(check({**pick, **update}).returncode, 0)
        self.assertNotEqual(check({**plain, 'folder': 'GAME'}).returncode, 0)
        # The image reader finds the game and reads its files back.
        reader = WORK / 'pc98-fat'
        subprocess.check_call([os.environ.get('CXX', 'g++'), '-std=c++14', '-I' + str(ROOT / 'src'),
            str(ROOT / 'tests/pc98-fat.cpp'), '-o', str(reader)])
        unpacked = self.storage / 'unpacked'
        (unpacked / 'GAME/DAT_RPG').mkdir(parents=True); (unpacked / 'GAME/DAT_MAP').mkdir()
        (unpacked / 'AUTOEXEC.BAT').write_bytes(b'cd game')
        for rel, data in [('GAME/RPG.EXE', b'MZ'), ('GAME/DAT_RPG/PLAYER.DAT', b'p' * 1200),
                          ('GAME/DAT_MAP/MAP000.DAT', b'm')]:
            (unpacked / rel).write_bytes(data)
        out = subprocess.run([str(reader), str(imaged / 'game.hdi'), str(unpacked)],
                             capture_output=True, text=True)
        self.assertEqual(out.returncode, 0, out.stdout + out.stderr)
        self.assertIn("engine D2 in 'GAME'", out.stdout)
        self.assertIn('4 files, 0 mismatches', out.stdout)

    def test_in_game_menu_edits_the_running_game(self):
        self.game(self.games/'Running', title='Running')
        state = self.ui('cross,cross')                      # details, then play
        self.assertTrue(state['launchRequested'])
        key = state['entries'][0]['config']
        game = lambda actions='', snapshot=None: self.run_binary('--in-game', key, '--actions', actions,
                                                                 *(['--snapshot', snapshot] if snapshot else []))
        # The game's page with six rows; Resume first.
        state = game()
        self.assertTrue(state['inGame'])
        self.assertEqual((state['page'], state['setting'], state['inGameExit']), (8, 0, 0))
        self.assertEqual(game('cross')['inGameExit'], 1)            # Resume
        self.assertEqual(game('circle')['inGameExit'], 1)           # Circle resumes too
        self.assertEqual(game('down,down,down,down,down,cross')['inGameExit'], 2)   # Back to library
        # Display opens the game's own display page; a change is saved for
        # the game and marked for the engine to apply.
        state = game('down,down,cross')
        self.assertEqual((state['page'], state['inGameExit']), (1, 0))
        state = game('down,down,cross,cross')
        self.assertTrue(state['inGameChanged'])
        saved = json.loads((self.root/'config'/f'{key}.json').read_text())
        self.assertIn('fixedAspectRatio', saved)
        # Circle on a sub-page goes back to the in-game page, on its row.
        state = game('down,cross,circle')
        self.assertEqual((state['page'], state['setting'], state['inGameExit']), (8, 1, 0))
        # Audio: only the volume boost, which applies at once. Cross and
        # Right go up, Left goes down and wraps, Square goes back to off.
        state = game('down,down,down,cross')
        self.assertEqual((state['page'], state['inGameExit']), (9, 0))
        boost = lambda: json.loads((self.root/'config'/f'{key}.json').read_text()).get('audioBoost')
        state = game('down,down,down,cross,cross,right')
        self.assertTrue(state['inGameChanged'])
        self.assertEqual(boost(), 150)
        game('down,down,down,cross,down,left')              # one row: down stays on it
        self.assertEqual(boost(), 125)
        game('down,down,down,cross,left,left')
        self.assertEqual(boost(), 400)
        game('down,down,down,cross,square')
        self.assertIsNone(boost())
        # Controls: a change saves this game's controls at once.
        state = game('down,cross,cross')
        self.assertTrue(state['inGameChanged'])
        self.assertTrue((self.root/'controls'/f'{key}.json').exists())
        # Only the game that is running: another key is refused.
        with self.assertRaises(subprocess.CalledProcessError):
            self.run_binary('--in-game', '0123456789abcdef', '--actions', '')
        game('', self.storage/'in-game.png')

    def test_in_game_save_anywhere_row(self):
        self.game(self.games/'Running', title='Running')
        key = self.ui('cross,cross')['entries'][0]['config']
        saves = {'page': 'saves', 'title': 'Save anywhere', 'subtitle': 'RPG Maker MV', 'focus': 0,
                 'rows': [{'k': 'plain', 'l': "Kept apart from the game's own saves. The game's save rules do not apply."},
                          {'k': 'action', 'l': 'Slot 1', 'v': 'Empty', 'n': 'Empty. <square> Save here and now.', 'sq': 'Save here'},
                          {'k': 'action', 'l': 'Slot 2', 'v': 'Empty', 'sq': 'Save here'}]}
        replies = self.root/'save-replies.json'

        def game(actions, answers, states='1', snapshot=None):
            replies.write_text(json.dumps(answers))
            return self.run_binary('--in-game', key, '--cheat-replies', str(replies), '--save-states', states,
                                   '--actions', actions, *(['--snapshot', snapshot] if snapshot else []))
        # Eight rows: Save anywhere after Resume, Back to library last.
        state = game('down,down,down,down,down,down,down,cross', [])
        self.assertEqual(state['inGameExit'], 2)
        game('down', [], snapshot=WORK/'in-game-saves.png')
        # Cross opens the script's "saves" page, on its first slot.
        state = game('down,cross', [saves])
        self.assertEqual((state['page'], state['cheatTitle'], state['cheatCalls'], state['setting']),
                         (15, 'Save anywhere', ['saves:0'], 1))
        game('down,cross', [saves], snapshot=WORK/'save-anywhere.png')
        # Square saves; Circle at the top leaves to the menu, on the row.
        state = game('down,cross,square,circle', [saves, saves, {'close': True}])
        self.assertEqual((state['page'], state['setting'], state['cheatCalls']), (8, 1, ['saves:0', 'square:1', 'back:1']))
        # Without save states (RGSS) the menu keeps its seven rows.
        state = game('down,cross', [{'page': 'main', 'title': 'Cheats', 'rows': []}], states='0')
        self.assertEqual(state['cheatCalls'], [])

    def test_in_game_cheats_page_follows_the_script(self):
        self.game(self.games/'Running', title='Running')
        key = self.ui('cross,cross')['entries'][0]['config']
        main = {'page': 'main', 'title': 'Cheats', 'subtitle': 'RPG Maker VX Ace', 'focus': 0,
                'rows': [{'k': 'number', 'l': 'Gold', 'v': '0 G', 'x': 0, 'lo': 0, 'hi': 99999999,
                          'n': "<cross> Type how much gold you want. Up to {}, this game's own limit.", 'a': ['99,999,999']},
                         {'k': 'nav', 'l': 'Party'}, {'k': 'toggle', 'l': 'Door open', 'on': False, 'r': 1},
                         {'k': 'number', 'l': 'Coins', 'v': '-5', 'x': -5, 'lo': -999, 'hi': 999},
                         {'k': 'action', 'l': 'Spot 1', 'v': 'Empty', 'sq': 'Save spot here'}]}
        replies = self.root/'cheat-replies.json'

        def game(actions, answers, snapshot=None):
            replies.write_text(json.dumps(answers))
            return self.run_binary('--in-game', key, '--cheat-replies', str(replies), '--actions', actions,
                                   *(['--snapshot', snapshot] if snapshot else []))
        open_cheats = 'down,down,down,down,down,cross'
        # With a cheat script the menu has seven rows: Cheats before Back to library.
        state = game('down,down,down,down,down,down,cross', [])
        self.assertEqual(state['inGameExit'], 2)
        state = game(open_cheats, [main])
        self.assertEqual((state['page'], state['cheatTitle'], state['cheatCalls']), (15, 'Cheats', ['open:0']))
        self.assertEqual([r['l'] for r in state['cheatRows']], ['Gold', 'Party', 'Door open', 'Coins', 'Spot 1'])
        # Cross on a number row opens the editor: nothing reaches the script
        # until Cross sets it. Up/Down change the marked digit, Left/Right
        # pick another; the value stays within the row's limits.
        state = game(open_cheats + ',cross,up,up', [main])
        self.assertEqual((state['cheatCalls'], state['cheatEditRow'], state['cheatEditValue']), (['open:0'], 0, '2'))
        self.assertEqual(state['cheatEditText'], '00,000,00[2]')
        state = game(open_cheats + ',cross,up,up,left,up,right,down,down,down,down', [main])
        self.assertEqual((state['cheatEditValue'], state['cheatEditText']), ('8', '00,000,00[8]'))
        state = game(open_cheats + ',cross,square', [main])
        self.assertEqual(state['cheatEditValue'], '99999999')
        gold = {'page': 'main', 'title': 'Cheats', 'm': 'Gold is now {}.', 'a': ['12'],
                'set': [[0, dict(main['rows'][0], v='12 G', x=12)]]}
        state = game(open_cheats + ',cross,up,up,left,up,cross', [main, gold])
        self.assertEqual(state['cheatCalls'], ['open:0', 'set:12:0'])
        self.assertEqual((state['cheatEditRow'], state['cheatRows'][0]['v'], state['message']), (-1, '12 G', 'Gold is now 12.'))
        # Circle leaves the editor without a call; the page stays.
        state = game(open_cheats + ',cross,up,circle', [main])
        self.assertEqual((state['cheatCalls'], state['cheatEditRow'], state['page']), (['open:0'], -1, 15))
        # Triangle flips the sign where the row allows below zero.
        state = game(open_cheats + ',down,down,down,cross,triangle', [main])
        self.assertEqual(state['cheatEditValue'], '5')
        # Left, Right and Square on a number row do nothing; on other rows
        # they go to the script with the focused row.
        state = game(open_cheats + ',left,right,square,down,down,down,down,square', [main, main])
        self.assertEqual(state['cheatCalls'], ['open:0', 'square:4'])
        game(open_cheats + ',cross,up,up,left,up', [main], self.storage/'in-game-cheats-editor.png')
        # Circle asks the script; "close" goes back to the menu on the Cheats row.
        state = game('down,down,down,down,down,cross,circle', [main, {'close': True}])
        self.assertEqual((state['page'], state['setting'], state['inGameExit']), (8, 5, 0))
        # "resume" closes the menu (teleport, open the save screen...).
        state = game(open_cheats + ',down,cross', [main, dict(main, resume=True)])
        self.assertEqual(state['inGameExit'], 1)
        # A failing script leaves the page with a message, never the game.
        state = game('down,down,down,down,down,cross', [None])
        self.assertEqual((state['page'], state['inGameExit']), (8, 0))
        self.assertIn('not available', state['message'])
        game('down,down,down,down,down,cross', [main], self.storage/'in-game-cheats.png')

    def test_details_screenshots_open_full_screen(self):
        import struct, zlib
        def png(w, h, rgb):
            raw = b''.join(b'\0' + bytes(rgb) * w for _ in range(h))
            chunk = lambda t, d: struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
            return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
                    chunk(b'IDAT', zlib.compress(raw)) + chunk(b'IEND', b''))
        self.game(self.games/'Shots', title='Shots')
        art = self.root/'art'/'shots'
        art.mkdir(parents=True)
        for i, rgb in enumerate([(200, 30, 30), (30, 200, 30), (30, 30, 200)], 1):
            (art/f'shot{i}.png').write_bytes(png(64, 36, rgb))
        # Details, then Down picks the first screenshot and Cross opens it.
        state = self.ui('cross,draw,down')
        self.assertEqual((state['shotsShown'], state['homeShotFocus'], state['homeViewing']), (3, 0, -1))
        state = self.ui('cross,draw,down,right,cross')
        self.assertEqual((state['homeShotFocus'], state['homeViewing']), (1, 1))
        # Left/Right and L/R page and wrap; Circle closes and keeps the details.
        state = self.ui('cross,draw,down,cross,left')
        self.assertEqual(state['homeViewing'], 2)
        state = self.ui('cross,draw,down,cross,r')
        self.assertEqual(state['homeViewing'], 1)
        state = self.ui('cross,draw,down,cross,l')
        self.assertEqual(state['homeViewing'], 2)
        state = self.ui('cross,draw,down,cross,circle')
        self.assertEqual(state['homeViewing'], -1)
        self.assertTrue(state['homeDetails'])
        self.assertFalse(state['launchRequested'])
        # Up returns to the game: Cross plays again.
        self.assertTrue(self.ui('cross,draw,down,up,cross')['launchRequested'])
        # A tap on the second screenshot opens it; a tap in the middle closes.
        state = self.ui('cross,draw,touch:500:450')
        self.assertEqual(state['homeViewing'], 1)
        self.assertEqual(self.ui('cross,draw,touch:500:450,touch:480:250')['homeViewing'], -1)
        # Play and Options sit under the cover.
        self.assertEqual(self.ui('cross,draw,touch:250:460')['homePanel'], 2)
        self.ui('cross,draw,down,cross', self.storage/'screenshot-viewer.png')
        self.ui('cross,draw,down', self.storage/'details-shots.png')

        # When achievements exist, Down moves through progress to the screenshots.
        (self.games/'Shots'/'hardrpg-achievements.json').write_text('[{"id":"one"}]')
        self.assertTrue(self.ui('cross,draw,down')['homeAchievementFocus'])
        self.assertEqual(self.ui('cross,draw,down,down,cross')['homeViewing'], 0)
        self.assertTrue(self.ui('cross,draw,down,down,up')['homeAchievementFocus'])
        self.assertIn('achievements', self.ui('cross,draw,touch:500:384'))
        self.assertEqual(self.ui('cross,draw,touch:500:450')['homeViewing'], 1)

    def test_touch_scroll_selection_and_filter_boundaries(self):
        for i in range(24): self.game(self.games/f'{i:02}',title=f'Game {i:02}')
        # Swiping the carousel moves the focus without launching.
        state=self.ui('drag:704:360:284')
        self.assertGreater(state['homeTarget'],0)
        self.assertFalse(state['launchRequested'])
        # The card right of the focused one: a tap focuses it, the next opens
        # its details, and Play in the details launches it.
        state=self.ui('touch:704:284')
        self.assertEqual(state['homeTarget'],1)
        self.assertFalse(state['homeDetails'])
        state=self.ui('touch:704:284,touch:704:284')
        self.assertTrue(state['homeDetails'])
        self.assertFalse(state['launchRequested'])
        state=self.ui('touch:704:284,touch:704:284,touch:96:460')
        self.assertTrue(state['launchRequested'])
        self.assertEqual(state['launchingName'],'Game 01')
        # The Add games card ends the shelf; Left stops at the first game.
        self.assertEqual(self.ui(','.join(['right']*30))['homeTarget'],24)
        self.assertEqual(self.ui(','.join(['right']*30+['left']*30))['homeTarget'],0)
        state=self.ui(','.join(['right']*30)+',cross')
        self.assertFalse(state['launchRequested'])
        self.assertTrue(state['browserOpen'])
        # The grid from the toolbar's view button: Down moves a whole row.
        state=self.ui('up,left,left,left,cross,down,down,down,right')
        self.assertTrue(state['homeGrid'])
        self.assertEqual(state['homeTarget'],11)
        # Touch dragging the grid scrolls down and stays there after redraw (no snap-back).
        state=self.ui('vdrag:480:420:180,draw,draw')
        self.assertTrue(state['homeGrid'])
        self.assertGreater(state['gridScroll'],100)
        # In the grid, Cross opens the same extended details panel as the carousel.
        state=self.ui('cross')
        self.assertTrue(state['homeDetails'])
        self.assertFalse(state['launchRequested'])
        state=self.ui('cross,cross')
        self.assertTrue(state['launchRequested'])
        state=self.ui('cross,circle')
        self.assertFalse(state['homeDetails'])
        # The view is kept between starts; the button goes on to the list,
        # then back to the carousel.
        self.assertEqual(self.ui('touch:39:91')['homeView'], 2)
        self.assertEqual(self.ui('touch:39:91')['homeView'], 0)
        self.assertEqual(self.ui('touch:39:91')['homeView'], 1)
        # Filter panel: favourites only (row 7), with no favourites, shows nothing.
        state=self.ui('up,cross,down,down,down,down,down,down,down,cross')
        self.assertEqual(state['homePanel'],1)
        self.assertEqual(state['homeEntries'],[])
        state=self.ui('up,cross,down,down,down,down,down,down,down,cross,circle,down,cross')
        self.assertEqual(state['homePanel'],0)
        self.assertFalse(state['launchRequested'])
        # Unplayed only keeps every game; the last row resets the filters.
        self.assertEqual(len(self.ui('up,cross,up,up,up,up,up,cross')['homeEntries']),24)
        state=self.ui('up,cross,down,down,down,down,down,down,down,cross,up,up,up,up,up,up,up,up,cross')
        self.assertEqual(len(state['homeEntries']),24)
    def test_play_time_favourites_and_sorting(self):
        for name in ['Alpha','Bravo','Charlie']:
            self.game(self.games/name,title=name)
        keys={e['name']:e['config'] for e in self.cmd('list')}
        activity=self.root/'activity.txt'
        activity.write_text(f"{keys['Alpha']} 100 50\n{keys['Bravo']} 300 10\n")
        names=lambda state: [e['name'] for e in state['homeEntries']]
        # Last played first, then the filter panel's sorts (rows 9 to 12); the
        # same sort again turns the order around.
        self.assertEqual(names(self.ui()),['Bravo','Alpha','Charlie'])
        sort=lambda row: 'up,cross'+',down'*row+',cross'
        self.assertEqual(names(self.ui(sort(10))),['Alpha','Bravo','Charlie'])
        self.assertEqual(names(self.ui(sort(10)+',cross')),['Charlie','Bravo','Alpha'])
        self.assertEqual(names(self.ui(sort(11))),['Alpha','Bravo','Charlie'])
        self.assertEqual(names(self.ui(sort(11)+',cross')),['Charlie','Bravo','Alpha'])
        # The options menu's first row stars the focused game; the filter keeps only stars.
        self.ui('triangle,cross')
        self.assertEqual((self.root/'favourite-games.txt').read_text().split(),[keys['Bravo']])
        self.assertEqual(names(self.ui('up,cross,down,down,down,down,down,down,down,cross')),['Bravo'])
        self.ui('triangle,cross')
        self.assertEqual((self.root/'favourite-games.txt').read_text().split(),[])
        # Playing records the start; returning from the game adds the time
        # played, a fresh boot (the game closed from the Vita's home) does not.
        state=self.ui(PLAY)
        self.assertTrue(state['launchRequested'])
        self.assertIn('running '+keys['Bravo'],activity.read_text())
        played=lambda: int(next(l for l in activity.read_text().splitlines() if l.startswith(keys['Bravo'])).split()[2])
        started=int(time.time())-120
        activity.write_text(f"{keys['Bravo']} {started} 10\nrunning {keys['Bravo']} {started}\n")
        self.run_binary('--returning','yes','--actions','')
        self.assertGreaterEqual(played(),130)
        self.assertNotIn('running',activity.read_text())
        activity.write_text(f"{keys['Bravo']} {started} 10\nrunning {keys['Bravo']} {started}\n")
        self.run_binary('--returning','no','--actions','')
        self.assertEqual(played(),10)
        self.assertNotIn('running',activity.read_text())

    def test_storage_page_measures_sorts_and_frees_space(self):
        sizes={'Small':3000,'Large':900000,'Middle':50000}
        for name,extra in sizes.items():
            path=self.game(self.games/name,title=name)
            (path/'Audio/BGM').mkdir(parents=True)
            (path/'Audio/BGM/track.bin').write_bytes(b'm'*extra)
        folder=lambda path: sum(f.stat().st_size for f in path.rglob('*') if f.is_file())
        want={name:folder(self.games/name) for name in sizes}
        archive=self.zip(self.games/'Packed.zip')
        # A link is not followed: its target is not in the game's folder.
        (self.games/'Small/outside').symlink_to(self.games/'Large')
        kept=self.root/'game-sizes.txt'
        # Settings, Storage (the row above Exit): largest first, all measured.
        storage=SETTINGS+',up,up,cross'
        state=self.ui(storage+',wait-sizes')
        self.assertEqual(state['page'],21)
        got=state['storage']
        self.assertFalse(got['running'])
        self.assertEqual([g['name'] for g in got['games']][:3],['Large','Middle','Small'])
        found={g['name']:int(g['files']) for g in got['games']}
        self.assertEqual({k:found[k] for k in want},want)
        self.assertEqual(found['Packed.zip'],archive.stat().st_size)
        total=sum(want.values())+archive.stat().st_size
        self.assertEqual(int(got['total']),total)
        self.assertEqual([(d['root'],int(d['games']),d['known']) for d in got['devices']],[(str(self.storage)+'/',total,True)])
        # Kept for the next start, which measures nothing again by itself.
        self.assertEqual(len(kept.read_text().splitlines()),5)
        (self.games/'Middle/patch.bin').write_bytes(b'p'*2000000)
        self.assertEqual(int(self.ui('measure-new-sizes,wait-sizes')['storage']['total']),total)
        # Opening the page does: the patched game is now the largest.
        self.assertEqual(self.ui(storage+',wait-sizes')['storage']['games'][0]['name'],'Middle')
        # A new game is measured in the background.
        self.game(self.games/'Added',title='Added')
        state=self.ui('measure-new-sizes,wait-sizes')
        self.assertIn(str(folder(self.games/'Added')),[g['files'] for g in state['storage']['games']])
        # The filter panel sorts the library by size, both ways.
        names=lambda state: [e['name'] for e in state['homeEntries']]
        order=['Middle','Large','Small','Added','Packed.zip']
        by_size='up,cross'+',down'*12+',cross'
        self.assertEqual(names(self.ui(by_size)),order)
        self.assertEqual(names(self.ui(by_size+',cross')),order[::-1])
        # Cross opens that game's settings, and Circle comes back to its row.
        state=self.ui(storage+',wait-sizes,down,cross')
        self.assertEqual((state['page'],state['configuredGame']),(8,'Large'))
        state=self.ui(storage+',wait-sizes,down,cross,circle')
        self.assertEqual((state['page'],state['setting'],state['gameOptions']),(21,1,False))
        # A tap picks a row and a second tap opens it; Circle leaves the page.
        self.assertEqual(self.ui(storage+',wait-sizes,touch:400:350')['setting'],2)
        self.assertEqual(self.ui(storage+',wait-sizes,touch:400:350,touch:400:350')['configuredGame'],'Small')
        state=self.ui(storage+',circle')
        self.assertEqual((state['page'],state['setting']),(0,13))
        # Deleting a game there comes back to the page without it.
        state=self.ui(storage+',wait-sizes,down,cross'+',down'*9+',cross,down,cross,wait-sizes')
        self.assertFalse((self.games/'Large').exists())
        self.assertEqual(state['page'],21)
        self.assertEqual([g['name'] for g in state['storage']['games']],['Middle','Small','Added','Packed.zip'])
        # A damaged sizes file only means measuring again.
        kept.write_text('nonsense')
        self.assertEqual(self.ui()['storage']['total'],'0')
        self.assertNotEqual(self.ui('measure-new-sizes,wait-sizes')['storage']['total'],'0')

    def test_storage_counts_shared_files_once(self):
        # A game added by itself from inside a listed collection, and a ZIP
        # with its unpacked copy.
        self.game(self.games/'Collection/One',title='One')
        self.game(self.games/'Collection/Two',title='Two')
        archive=self.zip(self.games/'Packed.zip')
        (self.root/'library-paths.txt').write_text(f"{self.games/'Collection/One'}\tdir\t\n")
        self.cmd('launch',archive,kind='zip',inner='Wrapper')
        copies=[p for p in (self.root/'cache').iterdir() if p.name.startswith('zip-')]
        self.assertEqual(len(copies),1)
        folder=lambda path: sum(f.stat().st_size for f in path.rglob('*') if f.is_file())
        state=self.ui(SETTINGS+',up,up,cross,wait-sizes')
        games={g['name']:g for g in state['storage']['games']}
        self.assertEqual(int(games['Packed.zip']['unpacked']),folder(copies[0]))
        self.assertIn('One',games)
        self.assertEqual(int(games['Collection/']['files']),folder(self.games/'Collection'))
        self.assertEqual(int(state['storage']['total']),
                         folder(self.games/'Collection')+archive.stat().st_size+folder(copies[0]))
        # The copy is the game's, not one of HardRPG's own files.
        self.assertLess(int(state['storage']['data']),folder(copies[0]))

    def test_language_setting_switches_at_once_and_is_kept(self):
        self.game(self.games/'Ace', 3, 'Ace')
        prefs = self.root/'launcher-preferences.json'
        language = SETTINGS+',down'*8    # Settings: Language is row 8
        self.assertEqual(self.ui(language)['language'], 'en')
        # Right (or Cross) moves to the next language and saves it at once.
        state = self.ui(language+',right')
        self.assertEqual(state['language'], 'es')
        self.assertEqual(json.loads(prefs.read_text())['language'], 'es')
        # The next start is in Spanish, and messages are made in it.
        self.assertEqual(self.ui()['language'], 'es')
        state = self.ui(SETTINGS+',cross,cross')
        self.assertEqual(state['message'], 'Ajustes de pantalla guardados para el próximo juego.')
        self.assertEqual(self.ui(language+',cross')['language'], 'pt-BR')
        state = self.ui(SETTINGS+',cross,cross')
        self.assertEqual(state['message'], 'Ajustes de tela salvos para o próximo jogo.')
        # Then Japanese and Chinese, in their own scripts.
        self.assertEqual(self.ui(language+',right')['language'], 'ja')
        state = self.ui(SETTINGS+',cross,cross')
        self.assertEqual(state['message'], '画面設定を次回のゲーム起動用に保存しました。')
        self.assertEqual(self.ui(language+',right')['language'], 'zh-Hans')
        state = self.ui(SETTINGS+',cross,cross')
        self.assertEqual(state['message'], '显示设置已保存，下次启动游戏时生效。')
        # Left goes back; Chinese wraps round to English.
        self.assertEqual(self.ui(language+',left')['language'], 'ja')
        self.assertEqual(self.ui(language+',right,right')['language'], 'en')
        self.assertEqual(json.loads(prefs.read_text())['language'], 'en')
        state = self.ui(SETTINGS+',cross,cross')
        self.assertEqual(state['message'], 'Display settings saved for the next game launch.')
        # A damaged or unknown language falls back to English.
        prefs.write_text('{"language": "xx"}')
        self.assertEqual(self.ui()['language'], 'en')

    def test_save_backups(self):
        ace = self.game(self.games/'Ace', 3, 'Ace')
        backups = self.root/'save-backups'/fnv('Ace')
        old = time.time() - 7200
        for n, text in ((1, b'first one'), (2, b'second')):
            (ace/f'Save0{n}.rvdata2').write_bytes(text)
            os.utime(ace/f'Save0{n}.rvdata2', (old + n, old + n))
        saves = GAME + ',scroll:7,cross'
        # Opening a game's Saves copies in what has no backup yet.
        state = self.ui(saves)
        self.assertEqual(state['page'], 16)
        self.assertEqual(state['message'], '2 saves copied to their backups.')
        slots = state['saves']['slots']
        self.assertEqual([(x['name'], x['number'], x['present']) for x in slots],
                         [('Save01.rvdata2', 1, True), ('Save02.rvdata2', 2, True)])
        self.assertEqual([[v['why'] for v in x['versions']] for x in slots], [['library'], ['library']])
        self.assertEqual(json.loads((backups/'game.json').read_text())['folder'], str(ace))
        # Nothing new: nothing copied again.
        self.assertEqual(self.ui(saves)['message'], '')
        # The game overwrote slot 1 (a save the hook did not see): the old
        # one is kept, the copy of the new one is not shown as a version.
        (ace/'Save01.rvdata2').write_bytes(b'overwritten by mistake')
        state = self.ui(saves + ',cross')
        self.assertEqual(state['page'], 17)
        self.assertEqual(len(state['saves']['slots'][0]['versions']), 2)
        self.assertEqual([v['size'] for v in state['saves']['shown']], [len(b'first one')])
        # Restoring an older save over a newer one asks, starting on Cancel.
        state = self.ui(saves + ',cross,cross')
        self.assertEqual((state['page'], state['setting'], state['saves']['question']), (18, 0, 0))
        self.assertEqual(self.ui(saves + ',cross,cross,cross')['page'], 17)
        self.assertEqual((ace/'Save01.rvdata2').read_bytes(), b'overwritten by mistake')
        state = self.ui(saves + ',cross,cross,down,cross')
        self.assertEqual(state['message'], 'Save restored. The one it replaced is kept as a backup.')
        self.assertEqual((ace/'Save01.rvdata2').read_bytes(), b'first one')
        self.assertFalse(list(ace.glob('*.hardrpg-*')))
        # The game's file is now the restored version: shown with that
        # version's own time, and not listed again as a version.
        first = [v for v in state['saves']['slots'][0]['versions'] if v['size'] == len(b'first one')]
        self.assertEqual(state['saves']['slots'][0]['now']['saved'], first[0]['saved'])
        self.assertEqual([v['size'] for v in state['saves']['shown']], [len(b'overwritten by mistake')])
        # The overwritten one is still there to switch back to.
        kept = [p.read_bytes() for p in (backups/'Save01.rvdata2').iterdir() if p.suffix == '.rvdata2']
        self.assertIn(b'overwritten by mistake', kept)
        # Square deletes a version, after asking.
        before = len(self.ui(saves + ',cross')['saves']['shown'])
        self.assertEqual(self.ui(saves + ',cross,square')['page'], 18)
        state = self.ui(saves + ',cross,square,down,cross')
        self.assertEqual((state['page'], state['message']), (17, 'Backup deleted.'))
        self.assertEqual(len(state['saves']['shown']), before - 1)
        # A version the save hook kept, with what it knew of the game.
        slot2 = backups/'Save02.rvdata2'
        (slot2/'20261101-120000.rvdata2').write_bytes(b'older second')
        (slot2/'20261101-120000.json').write_text(json.dumps(dict(saved=int(old) - 86400, why='save', map_name='Forest', level=7, leader='Grim')))
        shown = self.ui(saves + ',down,cross')['saves']['shown']
        self.assertEqual([(v['why'], v['map']) for v in shown], [('save', 'Forest')])

        # Starting the game records it; back in the library its changed
        # saves are copied in.
        self.ui(PLAY)
        self.assertTrue((self.root/'selection.json').exists())
        self.assertEqual((self.root/'save-backups'/'running.txt').read_text(), fnv('Ace'))
        (ace/'Save02.rvdata2').write_bytes(b'played on')
        os.utime(ace/'Save02.rvdata2', (old + 100, old + 100))
        self.ui()
        self.assertFalse((self.root/'save-backups'/'running.txt').exists())
        self.assertIn(b'played on', [p.read_bytes() for p in slot2.iterdir() if p.suffix == '.rvdata2'])

        # Switched off for the game: nothing is copied back from the library.
        self.ui(GAME + ',scroll:3,cross,down,down,down,cross')
        self.ui(PLAY)
        (ace/'Save02.rvdata2').write_bytes(b'while off')
        os.utime(ace/'Save02.rvdata2', (old + 200, old + 200))
        self.ui()
        self.assertNotIn(b'while off', [p.read_bytes() for p in slot2.iterdir() if p.suffix == '.rvdata2'])
        self.ui(GAME + ',scroll:3,cross,down,down,down,cross')

        # Removing the game with its files keeps a last copy of its saves.
        state = self.ui(GAME + ',scroll:9,cross,down,cross')
        self.assertFalse(ace.exists())
        self.assertIn(b'while off', [p.read_bytes() for p in slot2.iterdir() if p.suffix == '.rvdata2'])
        self.assertTrue(any(json.loads(p.read_text()).get('why') == 'removed' for p in slot2.glob('2*.json')))
        # Settings, Save backups lists it as not in the library.
        listing = SETTINGS + ',down' * 12 + ',cross'
        state = self.ui(listing)
        self.assertEqual(state['page'], 19)
        self.assertEqual([(g['name'], g['installed'], g['slots']) for g in state['saves']['games']], [('Ace', False, 2)])
        # Its saves can be looked at but not restored.
        state = self.ui(listing + ',cross')
        self.assertEqual((state['page'], state['saves']['installed']), (16, False))
        self.assertEqual(state['saves']['rows'], [1, 1, 4])
        state = self.ui(listing + ',cross,cross,cross')
        self.assertEqual((state['page'], state['message']), (17, 'Add the game to the library again to restore its saves.'))
        # The versions kept per save: 5, then 10 and so on.
        state = self.ui(listing + ',down,right')
        self.assertEqual(state['saves']['keep'], 10)
        self.assertEqual(json.loads((self.root/'launcher-preferences.json').read_text())['saveBackupVersions'], 10)
        self.ui(listing + ',down,left')

        # Back in the same folder: the missing saves come back on request.
        ace = self.game(self.games/'Ace', 3, 'Ace')
        state = self.ui(saves)
        self.assertEqual([x['present'] for x in state['saves']['slots']], [False, False])
        self.assertEqual(state['saves']['rows'], [1, 1, 2, 3])
        state = self.ui(saves + ',down,down,down,cross,cross')
        self.assertEqual(state['message'], '2 saves restored.')
        self.assertEqual((ace/'Save01.rvdata2').read_bytes(), b'first one')
        self.assertEqual((ace/'Save02.rvdata2').read_bytes(), b'while off')
        # After restoring an older version, a missing save comes back as that
        # version (what the game had last), not as the newest backup.
        shown = self.ui(saves + ',down,cross')['saves']['shown']
        older = [i for i, v in enumerate(shown) if v['size'] == len(b'older second')][0]
        state = self.ui(saves + ',down,cross' + ',down' * older + ',cross,down,cross')
        self.assertEqual((ace/'Save02.rvdata2').read_bytes(), b'older second')
        (ace/'Save02.rvdata2').unlink()
        state = self.ui(saves)
        self.assertEqual(state['saves']['rows'], [1, 1, 2, 3])
        self.ui(saves + ',down,down,down,cross,cross')
        self.assertEqual((ace/'Save02.rvdata2').read_bytes(), b'older second')

        # The same game added from elsewhere gets a new key: once its own
        # copy is gone, the old backups are offered to it.
        state = self.ui(GAME + ',scroll:9,cross,down,cross')
        elsewhere = self.game(self.storage/'other'/'Ace', 3, 'Ace')
        self.cmd('add-search', self.storage/'other')
        state = self.ui(saves)
        self.assertEqual(state['saves']['rows'], [0, 2])
        state = self.ui(saves + ',cross,cross')
        self.assertEqual(state['message'], "The earlier copy's saves are now this game's.")
        self.assertEqual([x['name'] for x in state['saves']['slots']], ['Save01.rvdata2', 'Save02.rvdata2'])
        self.assertFalse(backups.exists())
        state = self.ui(saves + ',down,down,down,cross,cross')
        self.assertEqual((elsewhere/'Save01.rvdata2').read_bytes(), b'first one')

    def test_english_fallback_and_complete_translations(self):
        tr = lambda lang, text, **kw: self.cmd('tr', language=lang, text=text, **kw)
        self.assertEqual(tr('es', 'Settings'), 'Ajustes')
        self.assertEqual(tr('pt-BR', 'Settings'), 'Ajustes')
        self.assertEqual(tr('pt-BR', 'Add games'), 'Adicionar jogos')
        self.assertEqual(tr('es', 'Starting {}', args=['Ace']), 'Iniciando Ace')
        self.assertEqual(tr('ja', 'Settings'), '設定')
        self.assertEqual(tr('zh-Hans', 'Starting {}', args=['Ace']), '正在启动 Ace')
        # Text with no translation (game names, paths, anything new) stays English.
        self.assertEqual(tr('es', 'A text nobody translated'), 'A text nobody translated')
        self.assertEqual(tr('pt-BR', 'Fixture game'), 'Fixture game')
        self.assertEqual(tr('en', 'Settings'), 'Settings')
        # Every row has both translations, keeps its placeholders, and every
        # character exists in the fonts the launcher ships.
        fonts = [ROOT/'assets/liberation.ttf', ROOT/'launcher/font-display.ttf']
        out = json.loads(subprocess.check_output([str(BINARY), *[a for f in fonts for a in ('--strings', str(f))],
                                                  '--strings-fallback', str(ROOT/'assets/wqymicrohei.ttf')], text=True))
        self.assertEqual(out['missingGlyphs'], [])
        self.assertEqual(len(out['en']), out['rows'], 'an English text is in the table twice')
        for code in ['es', 'pt-BR', 'ja', 'zh-Hans']:
            for english, text in out[code].items():
                with self.subTest(language=code, text=english):
                    self.assertTrue(text)
                    self.assertEqual(text.count('{}'), english.count('{}'))
                    # Button icons ("<cross>", "<l>") stay, as many of each.
                    self.assertEqual(sorted(re.findall(r'<[a-z]+>', text)), sorted(re.findall(r'<[a-z]+>', english)))

    def test_welcome_guide_shows_once_and_again_from_settings(self):
        self.game(self.games/'Ace', 3, 'Ace')
        prefs = self.root/'launcher-preferences.json'
        guide = lambda actions='': self.run_binary('--welcome', 'auto', '--actions', actions)
        # First start: the guide is up, on the language slide, in English.
        state = guide()
        self.assertTrue(state['welcomeActive'])
        self.assertEqual(state['welcomeSlide'], 0)
        self.assertFalse(state['homeActive'])
        # Cross goes on, Circle back; it is not marked seen until it ends.
        self.assertEqual(guide('cross,cross,cross,cross')['welcomeSlide'], 4)
        self.assertEqual(guide('cross,cross,circle')['welcomeSlide'], 1)
        self.assertEqual(guide('circle')['welcomeSlide'], 0)
        self.assertFalse(guide('cross,cross')['welcomeSeen'])
        self.assertTrue(guide()['welcomeActive'])
        # The library view slide (3): Left and Right choose carousel or grid,
        # saved at once; Cross still moves on.
        self.assertFalse(guide()['homeGrid'])
        state = guide('cross,cross,cross,right')
        self.assertEqual((state['welcomeSlide'], state['homeGrid']), (3, True))
        self.assertIs(json.loads(prefs.read_text())['homeGrid'], True)
        self.assertEqual(guide('cross,cross,cross,left,cross')['welcomeSlide'], 4)
        self.assertFalse(json.loads(prefs.read_text())['homeGrid'])
        # A second Right is the list; it stops there.
        state = guide('cross,cross,cross,right,right,right')
        self.assertEqual((state['welcomeSlide'], state['homeView']), (3, 2))
        self.assertEqual(json.loads(prefs.read_text())['homeView'], 'list')
        self.assertEqual(guide('cross,cross,cross,left,left')['homeView'], 0)
        # Down on the language slide switches the language at once.
        state = guide('down')
        self.assertEqual((state['language'], state['welcomeSlide']), ('es', 0))
        self.assertEqual(json.loads(prefs.read_text())['language'], 'es')
        # Cross on the last slide ends it: home, and it is remembered.
        state = guide('cross,'*8)
        self.assertFalse(state['welcomeActive'])
        self.assertTrue(state['homeActive'])
        self.assertTrue(state['welcomeSeen'])
        saved = json.loads(prefs.read_text())
        self.assertIs(saved['welcomeSeen'], True)
        self.assertEqual(saved['language'], 'es')
        self.assertFalse(guide()['welcomeActive'])
        # Settings, Welcome guide (row 9) shows it again; Start skips it.
        state = guide(SETTINGS+',down'*10+',cross')
        self.assertTrue(state['welcomeActive'])
        self.assertEqual(state['welcomeSlide'], 0)
        state = guide(SETTINGS+',down'*10+',cross,start')
        self.assertFalse(state['welcomeActive'])
        self.assertEqual(state['focus'], 1)   # back on Settings
        # Start on the first start skips it too, and that counts as seen.
        prefs.unlink()
        self.assertTrue(guide('start')['welcomeSeen'])
        self.assertFalse(guide()['welcomeActive'])
        # Its slides draw in every language.
        prefs.unlink()
        for lang in ['en', 'es', 'pt-BR', 'ja', 'zh-Hans']:
            for slide in range(8):
                shot = self.storage/f'welcome-{lang}-{slide}.png'
                self.run_binary('--welcome', 'auto', '--language', lang, '--actions', ','.join(['cross']*slide), '--snapshot', shot)
                self.assertGreater(shot.stat().st_size, 10000)

    def test_library_view_is_kept_between_starts(self):
        self.game(self.games/'Ace', 3, 'Ace')
        prefs = self.root/'launcher-preferences.json'
        self.assertEqual(self.ui()['homeView'], 0)
        # The toolbar's first button switches the view: carousel, grid, list,
        # and round again. The next start keeps the one used last.
        view = 'up,left,left,left,cross'
        self.assertTrue(self.ui(view)['homeGrid'])
        self.assertIs(json.loads(prefs.read_text())['homeGrid'], True)
        self.assertTrue(self.ui()['homeGrid'])
        self.assertEqual(self.ui(view)['homeView'], 2)
        self.assertEqual(json.loads(prefs.read_text())['homeView'], 'list')
        self.assertEqual(self.ui()['homeView'], 2)
        self.assertEqual(self.ui(view)['homeView'], 0)
        self.assertEqual(self.ui()['homeView'], 0)
        # 0.4.0 saved only "homeGrid".
        prefs.write_text('{"homeGrid": true}')
        self.assertEqual(self.ui()['homeView'], 1)

    def test_settings_choose_the_view_the_library_opens_in(self):
        self.game(self.games/'Ace', 3, 'Ace')
        prefs = self.root/'launcher-preferences.json'
        row = SETTINGS+',down'*7    # Settings: Library opens in is row 7
        self.assertEqual(self.ui(row)['startView'], -1)   # last used
        # Right (or Cross) steps: last used, carousel, grid, list. A view
        # chosen here shows at once.
        state = self.ui(row+',right,right,right')
        self.assertEqual((state['startView'], state['homeView']), (2, 2))
        self.assertEqual(json.loads(prefs.read_text())['homeStartView'], 'list')
        # It opens in the list even after the toolbar switched away.
        self.assertEqual(self.ui('up,left,left,left,cross')['homeView'], 0)
        self.assertEqual(self.ui()['homeView'], 2)
        # Left goes back (each start keeps the choice); the ends wrap round.
        self.assertEqual(self.ui(row+',left')['startView'], 1)
        self.assertEqual(self.ui(row+',left')['startView'], 0)
        self.assertEqual(self.ui(row+',left')['startView'], -1)
        self.assertEqual(json.loads(prefs.read_text())['homeStartView'], 'last')
        self.assertEqual(self.ui(row+',left')['startView'], 2)
        self.assertEqual(self.ui(row+',cross')['startView'], -1)
        # Last used: the view shown last, the list chosen just above.
        self.assertEqual(self.ui()['homeView'], 2)

    def test_mv_and_mz_games_are_found_and_explained(self):
        # MV for Windows keeps the game under www/; MZ (and MV for the web)
        # keeps js/ at the top beside index.html.
        mv = self.games/'Mv Game'
        (mv/'www/js').mkdir(parents=True)
        (mv/'www/js/rpg_core.js').write_text('//')
        (mv/'www/index.html').write_text('<html>')
        (mv/'package.json').write_text('{"name": "", "window": {"title": "Bunny Quest"}}')
        mz = self.games/'MzGame'
        (mz/'js').mkdir(parents=True)
        (mz/'js/rmmz_core.js').write_text('//')
        (mz/'index.html').write_text('<html>')
        (mz/'package.json').write_text('{"name": "rmmz-game"}')
        # A web folder without RPG Maker's core script is not a game.
        other = self.games/'Website'
        (other/'js').mkdir(parents=True)
        (other/'js/app.js').write_text('//')
        (other/'index.html').write_text('<html>')
        self.zip(self.games/'Packed.zip', inner='')
        with zipfile.ZipFile(self.games/'MvZip.zip', 'w') as z:
            z.writestr('Wrapper/www/js/rpg_core.js', '//')
            z.writestr('Wrapper/package.json', '{}')
        self.game(self.games/'Ace', 3, 'Ace')
        (self.root/'launcher-preferences.json').write_text('{"homeView": "list", "welcomeSeen": true}')
        state = self.ui()
        found = {e['name']: (e['kind'], e.get('format')) for e in state['homeEntries']}
        self.assertEqual(found['Bunny Quest'], ('game', 5))
        self.assertEqual(found['MzGame'], ('game', 6))   # no window title: the folder name
        self.assertEqual(found['MvZip.zip'], ('zip', 5))
        self.assertEqual(found['Website/'], ('folder', None))
        # Cross launches unpacked MV/MZ games on the mvmz backend.
        names = [e['name'] for e in state['homeEntries']]
        state = self.ui('down,'*names.index('Bunny Quest') + 'cross')
        self.assertTrue(state['launchRequested'])
        self.assertEqual(state['launchingName'], 'Bunny Quest')
        sel = json.loads((self.root/'selection.json').read_text())
        self.assertEqual(sel['backend'], 'mvmz')
        self.assertEqual(sel['engine'], 'mv')
        names = [e['name'] for e in self.ui()['homeEntries']]
        state = self.ui('down,'*names.index('MzGame') + 'cross')
        self.assertTrue(state['launchRequested'])
        sel = json.loads((self.root/'selection.json').read_text())
        self.assertEqual(sel['backend'], 'mvmz')
        self.assertEqual(sel['engine'], 'mz')
        names = [e['name'] for e in self.ui()['homeEntries']]
        state = self.ui('down,'*names.index('MvZip.zip') + 'cross')
        self.assertTrue(state['launchRequested'])
        sel = json.loads((self.root/'selection.json').read_text())
        self.assertEqual(sel['backend'], 'mvmz')
        self.assertEqual(sel['engine'], 'mv')
        # Every view draws them.
        for view in ['list', 'carousel', 'grid']:
            (self.root/'launcher-preferences.json').write_text('{"homeView": "%s", "welcomeSeen": true}' % view)
            shot = self.storage/f'mv-{view}.png'
            self.ui('', shot)
            self.assertGreater(shot.stat().st_size, 10000)

    def test_encrypted_mv_game_shows_key_guide_and_accepts_key(self):
        omori = self.games/'OMORI'
        (omori/'www/js/plugins').mkdir(parents=True)
        (omori/'www/data').mkdir(parents=True)
        (omori/'www/js/rpg_core.js').write_text('//')
        (omori/'www/js/plugins/Test.OMORI').write_bytes(b'\x00' * 32)
        (omori/'www/data/System.KEL').write_bytes(b'\x00' * 32)
        (omori/'www/index.html').write_text('<html>')
        (omori/'package.json').write_text('{"window": {"title": "OMORI"}}')
        (self.root/'launcher-preferences.json').write_text('{"homeView": "list", "welcomeSeen": true}')

        # Launching without any key file opens the on-screen guide instead of handing off.
        shot = self.storage/'omori-missing-key.png'
        state = self.ui('cross', shot)
        self.assertFalse(state['launchRequested'])
        self.assertEqual(state['missingKeyGame'], 'OMORI')
        self.assertEqual(state['missingKeyFolder'], str(omori))
        self.assertGreater(shot.stat().st_size, 10000)
        self.assertFalse((self.root/'selection.json').exists())

        # Invalid key stays on the guide sheet and does not write args.txt.
        state = self.run_binary('--actions', 'cross,cross', '--text', 'not-a-hex-key')
        self.assertFalse(state['launchRequested'])
        self.assertEqual(state['missingKeyGame'], 'OMORI')
        self.assertIn('32-character hex', state['message'])
        self.assertFalse((omori/'args.txt').exists())

        # Valid 32-hex key typed in the keyboard writes args.txt and launches immediately.
        key_hex = '0123456789abcdef0123456789abcdef'
        state = self.run_binary('--actions', 'cross,cross', '--text', key_hex.upper())
        self.assertTrue(state['launchRequested'])
        self.assertEqual(state['missingKeyFolder'], '')
        self.assertEqual((omori/'args.txt').read_text().strip(), '--' + key_hex)
        sel = json.loads((self.root/'selection.json').read_text())
        self.assertEqual(sel['backend'], 'mvmz')
        self.assertEqual(sel['engine'], 'mv')

        # Streamed appinfo.vdf with a decoy key and an OMORI.exe key launches directly.
        (omori/'args.txt').unlink()
        (self.root/'selection.json').unlink()
        decoy = b'other.exe\x00--aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\x00' + (b'\x00' * 70000)
        real = b'OMORI.exe\x00--' + key_hex.encode() + b'\x00'
        (omori/'appinfo.vdf').write_bytes(decoy + real)
        state = self.ui('cross')
        self.assertTrue(state['launchRequested'])
        self.assertEqual(state['missingKeyFolder'], '')

        # Launch_OMORI.bat also launches directly.
        (omori/'appinfo.vdf').unlink()
        (self.root/'selection.json').unlink()
        (omori/'Launch_OMORI.bat').write_text(f'@echo off\nstart /b OMORI.exe --{key_hex}\n')
        state = self.ui('cross')
        self.assertTrue(state['launchRequested'])
        self.assertEqual(state['missingKeyFolder'], '')

    def test_list_view(self):
        for i in range(14): self.game(self.games/f'{i:02}',title=f'Game {i:02}')
        (self.root/'launcher-preferences.json').write_text('{"homeView": "list", "welcomeSeen": true}')
        state = self.ui()
        self.assertEqual(state['homeView'], 2)
        # No title music in the list, even with music on.
        self.assertTrue(state['themeMusic'])
        self.assertEqual(state['themeFolder'], '')
        # Down and Up a row, Right and Left a page of ten; the Add games row
        # ends the list. Up from the first row goes to the toolbar.
        self.assertEqual(self.ui('down,down,down,up')['homeTarget'], 2)
        self.assertEqual(self.ui('right')['homeTarget'], 10)
        self.assertEqual(self.ui('right,right')['homeTarget'], 14)
        self.assertEqual(self.ui('right,right,left')['homeTarget'], 4)
        self.assertEqual(self.ui('up')['homeZone'], 1)
        # The list scrolls to keep the selection in view.
        self.assertEqual(self.ui()['listScroll'], 0)
        self.assertEqual(self.ui(','.join(['down']*12))['listScroll'], 3*37)
        # Cross plays at once: there are no details.
        state = self.ui('down,cross')
        self.assertTrue(state['launchRequested'])
        self.assertEqual(state['launchingName'], 'Game 01')
        self.assertTrue(self.ui('right,right,cross')['browserOpen'])
        # A tap picks a row; a tap on the picked row plays it.
        state = self.ui('touch:300:218')
        self.assertEqual(state['homeTarget'], 2)
        self.assertFalse(state['launchRequested'])
        state = self.ui('touch:300:218,touch:300:218')
        self.assertEqual(state['launchingName'], 'Game 02')
        # A drag scrolls; it stops at the last row.
        self.assertGreater(self.ui('vdrag:300:400:200')['listScroll'], 100)
        self.assertEqual(self.ui('vdrag:300:480:130,vdrag:300:480:130')['listScroll'], 5*37)
        # Triangle still opens a game's options; filters still apply.
        self.assertEqual(self.ui('triangle')['homePanel'], 2)
        self.assertEqual(self.ui('up,cross,'+'down,'*7+'cross')['homeEntries'], [])
        # It draws, and draws no pictures.
        shot = self.storage/'list.png'
        self.ui('down,down', shot)
        self.assertGreater(shot.stat().st_size, 10000)
        self.assertFalse((self.root/'cache/art').exists() and any((self.root/'cache/art').iterdir()))

    def test_a_start_shows_the_saved_library_then_the_scan(self):
        for name in ('Alpha', 'Beta', 'Gamma'): self.game(self.games/name, title=name)
        (self.root/'launcher-preferences.json').write_text('{"homeView": "list", "welcomeSeen": true, "homeStartView": "list"}')
        quick = lambda actions='': self.run_binary('--quick-start', 'yes', '--actions', actions)
        saved = self.root/'library-snapshot.txt'
        # The first start has nothing saved: it scans, and saves what it found.
        saved.unlink(missing_ok=True)
        state = quick()
        self.assertFalse(state['fromSnapshot'])
        self.assertTrue(saved.exists())
        names = [e['name'] for e in state['homeEntries']]
        self.assertEqual(sorted(names), ['Alpha', 'Beta', 'Gamma'])
        # The next start shows the saved library, and leaves the file as it is
        # when nothing changed.
        stamp = saved.stat().st_mtime_ns
        state = quick()
        self.assertTrue(state['fromSnapshot'])
        self.assertEqual([e['name'] for e in state['homeEntries']], names)
        self.assertEqual(quick('adopt-scan')['homeEntries'], state['homeEntries'])
        self.assertEqual(saved.stat().st_mtime_ns, stamp)
        # A game added while the app was closed: the saved list lacks it until
        # the scan is taken in, and the focused game stays focused.
        self.game(self.games/'Delta', title='Delta')
        focused = names[1]
        state = quick('down')
        self.assertNotIn('Delta', [e['name'] for e in state['homeEntries']])
        self.assertEqual(state['homeEntries'][state['homeTarget']]['name'], focused)
        state = quick('down,adopt-scan')
        after = [e['name'] for e in state['homeEntries']]
        self.assertIn('Delta', after)
        self.assertEqual(after[state['homeTarget']], focused)
        self.assertIn('Delta', saved.read_text())
        # A renamed game shows its new name straight away.
        self.cmd('rename', self.games/'Alpha', name='First')
        self.assertIn('First', [e['name'] for e in quick()['homeEntries']])
        # A damaged file is ignored: the start scans instead.
        saved.write_text('not a library')
        state = quick()
        self.assertFalse(state['fromSnapshot'])
        self.assertEqual(len(state['homeEntries']), 4)

    def test_interface_sounds_follow_what_an_input_did(self):
        self.game(self.games/'One',3,'One')
        self.game(self.games/'Two',3,'Two')
        self.assertEqual(self.ui()['sounds'],[])
        self.assertEqual(self.ui('right')['sounds'],['move'])
        # Nothing moves past the first game, so nothing sounds.
        self.assertEqual(self.ui('left')['sounds'],[])
        self.assertEqual(self.ui('square,circle')['sounds'],['open','back'])
        self.assertEqual(self.ui(SETTINGS)['sounds'],['move','move','move','open'])
        self.assertEqual(self.ui(SETTINGS+',down,circle')['sounds'][-2:],['move','back'])
        state=self.ui(PLAY)
        self.assertTrue(state['launchRequested'])
        self.assertEqual(state['sounds'],['open','launch'])
        # A swipe ticks as cards pass, and a tap sounds like its button.
        self.assertIn('move',self.ui('drag:700:300:300')['sounds'])
        self.assertEqual(self.ui('loadexec-fail')['sounds'],['error'])

    def test_sound_settings(self):
        self.game(self.games/'One',3,'One')
        prefs=self.root/'launcher-preferences.json'
        sound=SETTINGS+',down'*11+',cross'    # Settings: Sound is row 11
        state=self.ui(sound)
        self.assertEqual(state['page'],13)
        self.assertEqual((state['menuSounds'],state['menuSoundVolume'],state['themeMusic'],state['musicVolume']),
                         (True,70,True,80))
        # Volumes step by ten; Cross wraps from 100 to 10, Square restores.
        self.assertEqual(self.ui(sound+',down,right')['menuSoundVolume'],80)
        self.assertEqual(self.ui(sound+',down,left,left')['menuSoundVolume'],60)
        self.assertEqual(self.ui(sound+',down,down,down'+',cross'*3)['musicVolume'],10)
        self.assertEqual(self.ui(sound+',down,down,down,square')['musicVolume'],80)
        self.assertEqual(json.loads(prefs.read_text())['musicVolume'],80)
        # Title music off: no game asks for it.
        self.assertTrue(self.ui()['themeFolder'].endswith('/One'))
        self.assertFalse(self.ui(sound+',down,down,cross')['themeMusic'])
        self.assertEqual(self.ui()['themeFolder'],'')
        self.assertIs(json.loads(prefs.read_text())['themeMusic'],False)
        # Menu sounds off: silent, except the launch.
        state=self.ui(sound+',cross')
        self.assertFalse(state['menuSounds'])
        self.assertEqual(self.ui('right,square,circle')['sounds'],[])
        self.assertEqual(self.ui(PLAY)['sounds'],['launch'])
        self.assertTrue(self.ui(sound+',square')['menuSounds'])

    def test_title_music_plays_for_the_highlighted_game_only(self):
        one=self.game(self.games/'One',3,'One')
        self.game(self.games/'Two',3,'Two')
        first=self.ui()['themeFolder']
        self.assertIn(first,(str(one),str(self.games/'Two')))
        self.assertNotEqual(self.ui('right')['themeFolder'],first)
        # Game settings keep the game's music; Settings, About and the
        # storage browser do not.
        self.assertEqual(self.ui(GAME)['themeFolder'],first)
        self.assertEqual(self.ui(SETTINGS)['themeFolder'],'')
        self.assertEqual(self.ui(ABOUT)['themeFolder'],'')
        self.assertEqual(self.ui('start')['themeFolder'],'')
        # The Add card at the end has none.
        self.assertEqual(self.ui('right,right')['themeFolder'],'')

    def test_launcher_preferences_and_artwork_keys(self):
        prefs=self.root/'launcher-preferences.json'
        # Settings: Game info and artwork is row 6, then Sound; Exit is last.
        # On that page automatic game info is first, then the adult artwork
        # blur, then the source keys: SteamGridDB, IGDB's client ID and
        # secret, RAWG.
        page=SETTINGS+',down'*6+',cross'
        self.assertEqual(self.ui(page)['page'],12)
        # Automatic game info starts on and is saved when switched off.
        self.assertTrue(self.ui()['autoGameInfo'])
        self.ui(page+',cross')
        self.assertIs(json.loads(prefs.read_text())['autoGameInfo'],False)
        self.assertFalse(self.ui()['autoGameInfo'])
        self.ui(page+',cross')
        self.assertTrue(self.ui()['autoGameInfo'])
        info=page+',down'

        self.assertTrue(self.ui(SETTINGS+',down'*14+',cross')['exitRequested'])
        # Confirm button (row 9): System, Cross, Circle, saved; Left goes back.
        self.assertEqual(self.ui(SETTINGS+',down'*9+',cross')['confirmButton'],'cross')
        self.assertEqual(json.loads(prefs.read_text())['confirmButton'],'cross')
        self.assertEqual(self.ui(SETTINGS+',down'*9+',right')['confirmButton'],'circle')
        self.assertEqual(json.loads(prefs.read_text())['confirmButton'],'circle')
        self.assertEqual(self.ui('')['confirmButton'],'circle')
        self.assertEqual(self.ui(SETTINGS+',down'*9+',cross')['confirmButton'],'system')
        self.assertEqual(self.ui(SETTINGS+',down'*9+',left')['confirmButton'],'circle')
        self.assertEqual(self.ui(SETTINGS+',down'*9+',left,left')['confirmButton'],'system')
        # The blur starts off; an old file's "blurAdult": true is not read.
        prefs.write_text('{"blurAdult": true}')
        self.assertFalse(self.ui()['blurAdult'])
        state=self.ui(info+',cross')
        self.assertTrue(state['blurAdult'])
        self.assertIs(json.loads(prefs.read_text())['blurAdultArtwork'],True)
        self.assertTrue(self.ui()['blurAdult'])
        self.ui(info+',cross')
        self.assertFalse(self.ui()['blurAdult'])
        prefs.write_text('{broken')
        self.assertFalse(self.ui()['blurAdult'])           # a damaged file falls back to no blur
        self.ui(info+',square')                            # Square on the blur row removes nothing
        keys=info+',down'
        grid,rawg=self.root/'steamgriddb-key.txt',self.root/'rawg-key.txt'
        # Typed keys keep only letters and digits.
        self.run_binary('--text','ab12-CD 34','--actions',keys+',cross')
        self.assertEqual(grid.read_text(),'ab12CD34\n')
        self.run_binary('--text','rawg99','--actions',keys+',down,down,down,cross')
        self.assertEqual(rawg.read_text(),'rawg99\n')
        self.run_binary('--text','client1','--actions',keys+',down,cross')
        self.run_binary('--text','secret2','--actions',keys+',down,down,cross')
        self.assertEqual((self.root/'igdb-client-id.txt').read_text(),'client1\n')
        self.assertEqual((self.root/'igdb-client-secret.txt').read_text(),'secret2\n')
        self.run_binary('--text','--cancel','--actions',keys+',cross')
        self.assertEqual(grid.read_text(),'ab12CD34\n')
        self.ui(keys+',square')
        self.assertFalse(grid.exists())
        self.assertTrue(rawg.exists())

    def test_search_filters_keep_launch_identity_and_names(self):
        self.game(self.games/'AO',1,'Ao Oni')
        self.game(self.games/'Moon',1,'To the Moon')
        self.game(self.games/'Ace',3,'BLACK SOULS')
        state=self.run_binary('--actions','','--search','ao')
        self.assertEqual([x['name'] for x in state['homeEntries']],['Ao Oni'])
        self.assertEqual(state['query'],'ao')
        state=self.run_binary('--actions',PLAY,'--search','ao')
        self.assertTrue(state['launchRequested'])
        self.assertEqual(json.loads((self.root/'selection.json').read_text())['path'],'AO')
        # Circle clears the search.
        self.assertEqual(len(self.run_binary('--actions','circle','--search','ao')['homeEntries']),3)
        state=self.run_binary('--actions','r','--search','')
        self.assertEqual(state['engineFilter'],1)
        self.assertEqual(len(state['homeEntries']),2)
        state=self.run_binary('--actions','r,r')
        self.assertEqual(state['engineFilter'],3)
        self.assertEqual([x['name'] for x in state['homeEntries']],['BLACK SOULS'])
        self.assertFalse(state['launchRequested'])
        self.assertEqual(self.ui('l')['engineFilter'],3)
    def test_error_history_keeps_every_report_once_and_exports_one(self):
        # Two identical crashes in the same second stay two reports; reading the
        # retained copy at the next boot adds no third.
        for name,trace in [('Ao Oni','same.rb:1'),('Ao Oni','same.rb:1'),('Hylics','other.rb:2')]:
            (self.root/'active-game.json').write_text(json.dumps({'name':name}))
            report=self.root/'last-error.txt'
            report.write_text(trace+'\n')
            os.utime(report,(1700000000,1700000000))
            self.ui('circle')
            self.ui()
        state=self.ui(SETTINGS+',down,down,down,cross')
        self.assertEqual(state['page'],4)
        self.assertEqual(sorted(x['game'] for x in state['errors']),['Ao Oni','Ao Oni','Hylics'])
        self.assertTrue(all(x['timestamp'] for x in state['errors']))
        state=self.ui(SETTINGS+',down,down,down,cross,cross,square')
        self.assertGreater(state['errorLines'],0)
        self.assertIn('Saved:',state['message'])
        self.assertEqual(len(list((self.root/'errors').glob('*.txt'))),3)
    def test_crash_rescue_asks_before_starting(self):
        # A Ruby error left a rescue (written by the engine, .json last):
        # Play asks first; Resume leaves a one-time request for crash_rescue.rb.
        self.game(self.games/'Ace', 3, 'Ace')
        rescue = self.root/'rescue'
        def leave():
            rescue.mkdir(exist_ok=True)
            base = rescue/fnv('Ace')
            base.with_suffix('.rescue').write_bytes(b'x')
            base.with_suffix('.meta').write_bytes(b'x')
            base.with_suffix('.json').write_text(json.dumps(dict(reason='battle', map_id=12, map_name='Desert',
                error='NoMemoryError', age_s=40, playtime_s=2220, written_at=int(time.time()) - 120)))
            return base
        base = leave()
        state = self.ui(PLAY)
        self.assertEqual(state['page'], 14)
        self.assertFalse((self.root/'selection.json').exists())
        self.assertEqual(self.ui(PLAY+',circle')['page'], 0)
        # Only a valid preview from this save narrows the action rows.
        preview = base.with_suffix('.shot')
        tap_preview = PLAY + ',touch:740:150'
        meta_path = base.with_suffix('.json')
        meta = json.loads(meta_path.read_text())
        preview.write_bytes(struct.pack('<4sII', b'HRG1', 64, 48) + bytes([24, 180, 72, 255]) * (64 * 48))
        self.assertTrue(self.ui(tap_preview)['launchRequested'])  # an older save ignores the image
        (self.root/'selection.json').unlink()
        meta_path.write_text(json.dumps({**meta, 'preview': True}))
        self.assertEqual(self.ui(tap_preview)['page'], 14)
        self.assertFalse((self.root/'selection.json').exists())
        preview.write_bytes(b'truncated')
        self.assertTrue(self.ui(tap_preview)['launchRequested'])
        (self.root/'selection.json').unlink()
        self.ui(PLAY+',cross')
        self.assertTrue((self.root/'selection.json').exists())
        self.assertTrue(base.with_suffix('.resume').exists())
        # Start normally clears a request left over; the rescue stays offered.
        (self.root/'selection.json').unlink()
        self.ui(PLAY+',down,cross')
        self.assertTrue((self.root/'selection.json').exists())
        self.assertFalse(base.with_suffix('.resume').exists())
        self.assertTrue(base.with_suffix('.json').exists())
        # Discard removes every file and returns home; Play then just plays.
        (self.root/'selection.json').unlink()
        base.with_suffix('.shot.part').write_bytes(b'interrupted preview write')
        state = self.ui(PLAY+',down,down,cross')
        self.assertEqual(state['page'], 0)
        self.assertIn('discarded', state['message'])
        self.assertEqual(list(rescue.iterdir()), [])
        self.assertFalse((self.root/'selection.json').exists())
        self.ui(PLAY)
        self.assertTrue((self.root/'selection.json').exists())
        # From the game's settings page, Play asks too; Circle goes back to it.
        (self.root/'selection.json').unlink()
        leave()
        play_row = GAME+',down,down,down,down,down,down,down,down'
        self.assertEqual(self.ui(play_row+',cross')['page'], 14)
        self.assertEqual(self.ui(play_row+',cross,circle')['page'], 8)
        # A copy the writer left when the game stopped without an error (power
        # loss, closed app) is offered the same way.
        base.with_suffix('.json').write_text(json.dumps(dict(reason='transfer', map_id=3, written_at=int(time.time()) - 60)))
        self.assertEqual(self.ui(PLAY)['page'], 14)
    def test_error_from_another_app_is_kept_but_not_shown(self):
        # Every HardRPG app shares the data folder. A report written by another
        # app's game goes to the history; the launcher does not open it.
        (self.root/'active-game.json').write_text(json.dumps({'name':'Infinite Fusion'}))
        (self.root/'last-error.txt').write_text('elsewhere.rb:1\n')
        (self.root/'last-error.txt.owner').write_text('OTHER0001')
        state=self.ui('')
        self.assertEqual(state['errorLines'],0)
        self.assertTrue(state['homeActive'])
        self.assertFalse((self.root/'last-error.txt').exists())
        self.assertFalse((self.root/'last-error.txt.owner').exists())
        state=self.ui(SETTINGS+',down,down,down,cross')
        self.assertEqual([x['game'] for x in state['errors']],['Infinite Fusion'])
        # A report from this app (the host has no title ID) still opens.
        (self.root/'last-error.txt').write_text('here.rb:2\n')
        self.assertGreater(self.ui('')['errorLines'],0)
    def test_nested_games_engine_detection_and_keys(self):
        a = self.game(self.games / 'Collection/Game', 3, 'Ace')
        b = self.game(self.games / 'Other/Game', 2, 'VX')
        self.game(self.games / 'XP', 1, 'XP')
        listing = self.cmd('list')
        self.assertEqual([x['kind'] for x in listing], ['folder', 'folder', 'game'])
        self.assertEqual(self.cmd('game', a)[0]['rgss'], 3)
        self.assertEqual(self.cmd('game', b)[0]['rgss'], 2)
        x = self.cmd('launch', a)
        self.assertEqual(x, dict(source='games', path='Collection/Game',
            config=fnv('Collection/Game'), rgss=3, rtp=[]))
        self.assertNotEqual(x['config'], self.cmd('launch', b)['config'])
        self.assertEqual(json.loads((self.root/'selection.json').read_text()), self.cmd('launch', b))
        self.assertEqual(self.ui('cross')['entries'][0]['name'], 'Ace')
        self.assertEqual(self.ui('cross,circle')['entries'], listing)
        # A collection opens on its first game, wherever the focus was.
        state = self.ui('right,cross')
        self.assertEqual([e['name'] for e in state['homeEntries']], ['VX'])
        self.assertEqual(state['homeTarget'], 0)
    def test_case_script_and_archive_detection(self):
        p = self.games / 'Case'; p.mkdir()
        (p/'gAmE.InI').write_text('[gAmE]\nTITLE=Pokémon\nScripts=Data\\Scripts.rvdata2\n')
        self.assertEqual(self.cmd('game', p)[0]['name'], 'Pokémon')
        (p/'gAmE.InI').write_text('[Game]\n')
        (p/'Game.rgss2a').write_bytes(b'archive')
        self.assertEqual(self.cmd('game', p)[0]['rgss'], 2)
        (p/'gAmE.InI').write_bytes(b'[Game]\nTitle=bad\xff title\nLibrary=RGSS301.dll\n')
        self.assertEqual(self.cmd('game', p)[0]['name'], 'bad? title')

    def test_launcher_config_switches_persist_validate_and_keep_other_options(self):
        file = self.root / 'launcher-config.json'
        config = lambda: json.loads(file.read_text())
        # Display, by command: unknown keys stay, invalid values change nothing.
        file.write_text(json.dumps(dict(preloadScript=['keep.rb'], SESourceCount=6)))
        self.call([{'op':'set-display','key':'fixedAspectRatio','value':False},
            {'op':'set-display','key':'integerScalingActive','value':True},
            {'op':'set-display','key':'smoothScaling','value':1}])
        self.assertEqual(config(), dict(preloadScript=['keep.rb'], SESourceCount=6,
            fixedAspectRatio=False, integerScalingActive=True, integerScalingLastMile=False,
            smoothScaling=1, smoothScalingDown=1))
        self.ui(SETTINGS+',cross,square')
        self.assertTrue(config()['fixedAspectRatio'])
        # Filtering: Sharp (5) is the default; Cross goes Sharp, Bilinear,
        # Nearest, Sharp. Sharp shrinks with Bilinear; other numbers are refused.
        file.write_text(json.dumps(dict(preloadScript=['keep.rb'])))
        filtering = SETTINGS+',cross,down,down,cross'
        for expected, down in ((1, 1), (0, 0), (5, 1)):
            self.ui(filtering)
            self.assertEqual((config()['smoothScaling'], config()['smoothScalingDown']), (expected, down))
        self.call([{'op':'set-display','key':'smoothScaling','value':2}])
        self.assertEqual(config()['smoothScaling'], 5)
        # Image quality: 16-bit is the default (no key written until changed);
        # Cross switches to 32 and back, Square resets to 16, other depths are refused.
        file.write_text(json.dumps(dict(preloadScript=['keep.rb'])))
        quality = SETTINGS+',cross,down,down,down'
        for expected in (32, 16, 32):
            self.ui(quality+',cross')
            self.assertEqual(config()['textureDepth'], expected)
        self.ui(quality+',square')
        self.assertEqual(config()['textureDepth'], 16)
        self.call([{'op':'set-display','key':'textureDepth','value':24}])
        self.assertEqual(config()['textureDepth'], 16)
        # Performance and speed: the overlay cycles, fast forward switches.
        file.write_text(json.dumps(dict(preloadScript=['keep.rb'])))
        speed = SETTINGS + ',down,down,down,down,cross'
        self.assertEqual(self.ui(speed)['page'], 5)
        for keys, expected in [(',cross', 1), (',right', 2), (',right', 3), (',right', 0), (',left', 3)]:
            self.ui(speed + keys)
            self.assertEqual(config()['performanceMetrics'], expected)
        self.ui(speed + ',square')
        self.assertEqual(config()['performanceMetrics'], 0)
        self.ui(speed + ',down,cross')
        self.assertIs(config()['fastForward'], False)
        self.ui(speed + ',down,left,square')
        self.assertEqual(config(), dict(preloadScript=['keep.rb'], performanceMetrics=0, fastForward=True))
        # Crash rescue: on unless switched off; Square puts it back on.
        self.ui(speed + ',down,down,cross')
        self.assertIs(config()['crashRescue'], False)
        self.ui(speed + ',down,down,square')
        self.assertIs(config()['crashRescue'], True)
        # Save backups: the same.
        self.ui(speed + ',down,down,down,cross')
        self.assertIs(config()['saveBackups'], False)
        self.ui(speed + ',down,down,down,square')
        self.assertIs(config()['saveBackups'], True)
        before = file.read_bytes()
        for key, invalid in [('SESourceCount', [7]), ('performanceMetrics', [-1, 4, True, 'FPS']),
                             ('fastForward', [0, 1, 'on', None]), ('crashRescue', [0, 'off', None]),
                             ('saveBackups', [0, 'off', None])]:
            for value in invalid:
                with self.subTest(key=key, value=value):
                    self.assertIn('error', self.cmd('set-display', key=key, value=value))
                    self.assertEqual(file.read_bytes(), before)

    def test_stale_game_ini_yields_to_the_ini_that_has_the_archive(self):
        # The Windows To the Moon: Game.ini is left over, the data is "To the Moon.rgssad".
        ini = '[Game]\nTitle=Renamed XP\nLibrary=RGSS102E.dll\nScripts=Data\\Scripts.rxdata\n'
        p = self.games / 'Renamed'; p.mkdir()
        (p/'Game.ini').write_text(ini)
        (p/'To the Moon.ini').write_text(ini)
        (p/'To the Moon.rgssad').write_bytes(b'archive')
        self.assertEqual(self.cmd('game', p)[0]['rgss'], 1)
        self.assertEqual(self.cmd('launch', p)['execName'], 'To the Moon')
        # Some copies (issue 45) add a picker, Launcher.ini + Launcher.rgssad,
        # whose [Launcher] Game= starts the real game: it is not the game.
        (p/'Launcher.ini').write_text('[Game]\nLibrary=RGSS104E.dll\nScripts=Data\\Scripts.rxdata\n'
                                      'Title=Launcher\n\n[Launcher]\nGame=To the Moon\n')
        (p/'Launcher.rgssad').write_bytes(b'archive')
        self.assertEqual(self.cmd('launch', p)['execName'], 'To the Moon')
        # Game.ini keeps winning whenever its own data is there.
        for own in ['Game.rgssad', 'Data']:
            q = self.games / ('Kept' + own.replace('.', '')); q.mkdir()
            (q/'Game.ini').write_text(ini)
            (q/'Other.ini').write_text(ini)
            (q/'Other.rgssad').write_bytes(b'archive')
            (q/own).mkdir() if own == 'Data' else (q/own).write_bytes(b'archive')
            self.assertNotIn('execName', self.cmd('launch', q))

    def test_named_game_ini_handoff_and_zip(self):
        p = self.games / 'Named'; p.mkdir()
        ini = '[Game]\nTitle=Named XP\nLibrary=RGSS102E.dll\nScripts=Data\\Scripts.rxdata\n'
        (p/'Updater.ini').write_text('[Settings]\nVersion=1\n')
        (p/'Uranium.ini').write_text(ini)
        (p/'Uranium.rgssad').write_bytes(b'archive')
        self.assertEqual(self.cmd('game', p)[0]['rgss'], 1)
        self.assertEqual(self.cmd('launch', p)['execName'], 'Uranium')
        archive = self.games / 'Named.zip'
        with zipfile.ZipFile(archive, 'w') as z:
            z.writestr('Wrapper/Uranium.ini', ini)
            z.writestr('Wrapper/Uranium.rgssad', b'archive')
        self.assertEqual(next(x for x in self.cmd('list') if x['kind']=='zip')['rgss'], 1)
        self.assertEqual(self.call([{'op':'launch','path':str(archive),
                                    'kind':'zip','inner':'Wrapper'}])[0]['execName'], 'Uranium')

    def test_named_ini_ambiguity_and_game_ini_precedence(self):
        p = self.games / 'Ambiguous'; p.mkdir()
        ini = '[Game]\nLibrary=RGSS102E.dll\nScripts=Data\\Scripts.rxdata\n'
        (p/'First.ini').write_text(ini)
        (p/'Second.ini').write_text(ini)
        self.assertIn('error', self.cmd('game', p))
        (p/'Game.ini').write_text(ini)
        selected = self.cmd('launch', p)
        self.assertEqual(selected['rgss'], 1)
        self.assertNotIn('execName', selected)


    def test_external_references_preserve_games_and_saves(self):
        external = self.game(self.storage / 'Existing/Game')
        save = external/'Save01.rvdata2'; save.write_bytes(b'keep save')
        data = hashlib.sha256((external/'payload.bin').read_bytes()).digest()
        self.assertEqual(self.cmd('add', external), 1)
        self.assertEqual(self.cmd('add', external), 0)
        x = self.cmd('launch', external)
        self.assertEqual(x['source'], 'external')
        self.assertEqual(x['config'], fnv(str(external)))
        self.assertTrue(any(e['path'] == str(external) for e in self.cmd('list')))
        self.assertEqual(save.read_bytes(), b'keep save')
        self.assertEqual(hashlib.sha256((external/'payload.bin').read_bytes()).digest(), data)
        external.rename(external.with_name('offline'))
        self.assertEqual(self.cmd('list'), [])
        self.assertIn(str(external), (self.root/'library-paths.txt').read_text())

    def test_search_paths_refresh_persist_remove_and_cancel(self):
        collection = self.storage/'Collection'; collection.mkdir()
        self.assertEqual(self.cmd('add-search', collection), 0)
        game = self.game(collection/'Later')
        self.assertEqual(self.cmd('list')[0]['path'], str(game))
        self.assertEqual(self.cmd('search-folders'), [str(collection)])
        self.cmd('remove-search', collection)
        self.assertEqual(self.cmd('list'), [])
        self.assertTrue((game/'payload.bin').exists())
        self.assertIn('cancelled', self.cmd('add-search', collection, cancel='yes')['error'])
        self.assertEqual(self.cmd('search-folders'), [])

    def test_wrapped_zip_plays_its_game(self):
        # One game inside a wrapper folder ("Game 1.3/Game.ini") plays from
        # the details page, without opening the ZIP as a one-game collection.
        self.zip(self.games/'wrapped.zip')
        state = self.ui(PLAY)
        self.assertTrue(state['launchRequested'])
        self.assertEqual(state['launchFormat'], 3)
        self.assertEqual(state['launchingName'], 'wrapped.zip')

    def test_zip_cache_and_save_identity_match_ruby(self):
        zip_path = self.zip(self.games/'wrapped.zip')
        self.assertEqual(self.cmd('list')[0]['kind'], 'zip')
        nested = self.cmd('list', zip_path, kind='zip')
        self.assertEqual(nested[0]['inner'], 'Wrapper')
        x = self.cmd('launch', zip_path, kind='zip', inner='Wrapper')
        key = fnv('wrapped.zip!/Wrapper')
        self.assertEqual(x['path'], 'zip-'+key)
        dest = self.root/'cache'/x['path']
        self.assertEqual((dest/'Data/test.bin').read_bytes(), b'archive data'*30000)
        marker = ['wrapped.zip!/Wrapper',zip_path.stat().st_size,int(zip_path.stat().st_mtime)]
        self.assertEqual((dest/'.hardrpg-source').read_text(), json.dumps(marker, separators=(',',':'),ensure_ascii=False))
        (dest/'Save01.rvdata2').write_bytes(b'save')
        self.assertEqual(self.cmd('launch', zip_path, kind='zip', inner='Wrapper'), x)
        self.assertEqual((dest/'Save01.rvdata2').read_bytes(), b'save')
        # A copy already unpacked (by this or an older HardRPG, which wrote the
        # same marker) is reused as it is: nothing is unpacked again.
        (dest/'Data/test.bin').unlink()
        self.assertEqual(self.cmd('launch', zip_path, kind='zip', inner='Wrapper'), x)
        self.assertFalse((dest/'Data/test.bin').exists())
        with zipfile.ZipFile(zip_path,'a') as z: z.writestr('extra.txt',b'changed')
        self.assertIn('ZIP changed', self.cmd('launch',zip_path,kind='zip',inner='Wrapper')['error'])
        self.assertEqual((dest/'Save01.rvdata2').read_bytes(),b'save')

    def test_unpacked_zip_game_stays_listed_after_its_zip_is_deleted(self):
        zip_path = self.zip(self.games/'wrapped.zip')
        x = self.cmd('launch', zip_path, kind='zip', inner='Wrapper')
        dest = self.root/'cache'/x['path']
        (dest/'Save01.rvdata2').write_bytes(b'save')
        zip_path.unlink()
        listed = self.cmd('refresh')
        self.assertEqual([e['name'] for e in listed], ['ZIP game'])
        # Same identity as the ZIP game: settings, controls, names and saves follow.
        state = self.ui(PLAY)
        self.assertTrue(state['launchRequested'])
        selection = json.loads((self.root/'selection.json').read_text())
        self.assertEqual((selection['source'], selection['path'], selection['config']),
                         ('cache', x['path'], x['config']))
        self.assertEqual((dest/'Save01.rvdata2').read_bytes(), b'save')
        # Its game files are now the unpacked copy: one question, about that copy.
        state = self.ui(GAME+',scroll:9,cross')
        self.assertEqual(state['removeQuestion'], [str(dest)])
        self.ui(GAME+',scroll:9,cross,down,cross')
        self.assertFalse(dest.exists())
        self.assertEqual(self.cmd('refresh'), [])
    def test_remove_from_library_asks_about_files_one_question_at_a_time(self):
        plain = self.game(self.games/'Plain', title='Plain game')
        zip_path = self.zip(self.games/'packed.zip')
        x = self.cmd('launch', zip_path, kind='zip', inner='Wrapper')
        dest = self.root/'cache'/x['path']
        names = lambda: sorted(e['name'] for e in self.cmd('refresh'))
        def remove(name, keys=''):
            return self.ui(self.to(name) + GAME + ',scroll:9,cross' + keys)
        # First the game files (the ZIP), then the unpacked copy; No by default.
        self.assertEqual(remove('packed.zip')['removeQuestion'], [str(zip_path)])
        self.assertEqual(remove('packed.zip', ',down,cross')['removeQuestion'], [str(dest)])
        # Circle at the second question cancels everything.
        state = remove('packed.zip', ',down,cross,circle')
        self.assertTrue(zip_path.exists() and dest.exists())
        self.assertEqual(names(), ['Plain game', 'packed.zip'])
        # Delete the ZIP, keep the unpacked copy: off the list, copy kept.
        state = remove('packed.zip', ',down,cross,cross')
        self.assertFalse(zip_path.exists())
        self.assertTrue(dest.exists())
        self.assertEqual(names(), ['Plain game'])
        self.assertTrue(state['homeActive'])
        self.assertEqual(state['homeTarget'], 0)
        # Keeping the files only takes the game off the list; adding the folder shows it.
        self.assertIn('removed from the list', remove('Plain game', ',cross')['message'])
        self.assertTrue((plain/'Game.ini').exists())
        self.assertEqual(names(), [])
        self.cmd('add', self.games)
        self.assertEqual(names(), ['Plain game'])
        # Yes deletes the folder, and nothing of it stays hidden.
        self.assertEqual(remove('Plain game')['removeQuestion'], [str(plain)])
        remove('Plain game', ',down,cross')
        self.assertFalse(plain.exists())
        self.assertTrue(self.games.exists())
        self.game(self.games/'Plain', title='Plain game')
        self.assertEqual(names(), ['Plain game'])
    def test_achievements_combine_the_catalog_and_local_unlocks(self):
        game = self.game(self.games/'medals', title='Medals')
        other = self.game(self.games/'other', title='Other game')
        catalog = [{"id": "Award", "name": "Earned"},
                   {"id": "award", "name": "The secret", "description": "The ending", "hidden": True}]
        (game/'hardrpg-achievements.json').write_text(json.dumps(catalog))
        saved = self.root/'achievements'/fnv('medals')/'unlocked'
        saved.mkdir(parents=True)
        # Each marker holds its unlock time; the newest is listed first.
        for id_, when in (('Award', 1000), ('Unknown', 2000)):
            (saved/id_.encode().hex()).write_text(f'{when}\n')
        (saved/'junk').touch()

        details = self.to('Medals') + 'cross,draw'
        self.assertEqual(self.ui(details)['homeAchievementProgress'],
                         {'earned': 1, 'total': 2, 'percent': 50})
        keyboard = self.ui(details + ',down,cross')
        touch = self.ui(details + ',touch:500:470')
        self.assertEqual(touch['achievements'], keyboard['achievements'])
        self.assertEqual(touch['achievements'], [
            {'id': 'Unknown', 'name': 'Unknown', 'description': '', 'unlocked': True, 'unlockedAt': 2000},
            {'id': 'Award', 'name': 'Earned', 'description': '', 'unlocked': True, 'unlockedAt': 1000},
            {'name': 'Hidden achievement', 'description': '', 'unlocked': False}])
        self.assertFalse(touch['launchRequested'])
        back = self.ui(details + ',down,cross,circle')
        self.assertTrue(back['homeActive'] and back['homeDetails'] and back['homeAchievementFocus'])
        self.assertTrue(self.ui(details + ',down,touch:100:460')['launchRequested'])

        # A marker from before times were kept (empty) is dated by its file.
        marker = saved/'award'.encode().hex()
        marker.touch()
        os.utime(marker, (3000, 3000))
        finished = self.ui(details + ',down,cross')
        self.assertEqual(finished['homeAchievementProgress'], {'earned': 2, 'total': 2, 'percent': 100})
        self.assertEqual(finished['achievements'][0],
                         {'id': 'award', 'name': 'The secret', 'description': 'The ending', 'unlocked': True,
                          'unlockedAt': 3000})

        other_details = self.to('Other game') + 'cross,draw'
        self.assertNotIn('homeAchievementProgress', self.ui(other_details))
        (other/'hardrpg-achievements.json').write_text(json.dumps(catalog))
        self.assertEqual(self.ui(other_details)['homeAchievementProgress'],
                         {'earned': 0, 'total': 2, 'percent': 0})

    def steam_fixture(self, appid=42, rows=None, name='Medals'):
        """A canned Steam store search, achievements page and icons."""
        fixtures = self.storage/'steam'
        fixtures.mkdir(exist_ok=True)
        (fixtures/'storesearch.json').write_text(json.dumps({'items': [
            {'id': 7, 'name': name + ' Deluxe Soundtrack'}, {'id': appid, 'name': name}]}))
        if rows is None:
            rows = [{'api_name': 'FIRST', 'name': 'First steps', 'description': 'Start the game', 'hidden': False,
                     'icon_achieved': 'aa01.jpg', 'icon_unachieved': 'bb01.jpg'},
                    {'api_name': 'ENDING', 'name': 'The end', 'description': 'See the ending', 'hidden': True,
                     'icon_achieved': 'aa02.jpg', 'icon_unachieved': 'bb02.jpg'}]
        queries = {'queries': [
            {'queryKey': ['StoreItem', f'app_{appid}', 'default_info'], 'state': {'data': {}}},
            {'queryKey': ['achievements', appid, 'schema_v2'], 'state': {'data': {'appid': appid, 'groups': [
                {'id': 0, 'archived': False, 'ispublic': True, 'achievements': rows},
                {'id': 1, 'archived': True, 'ispublic': True, 'achievements': [
                    {'api_name': 'OLD', 'name': 'Archived', 'icon_achieved': 'cc.jpg'}]}]}}}]}
        ssr = json.dumps({'route': '/achievements/:appid', 'renderContext': {'queryData': json.dumps(queries)}})
        (fixtures/f'page-{appid}.html').write_text(
            '<html><body><div id="root"></div><script type="application/json" id="valve-ssr-data" '
            f'nonce="x">{ssr}</script></body></html>')
        for row in rows:
            for key in ('icon_achieved', 'icon_unachieved'):
                (fixtures/row[key]).write_bytes(b'\xff\xd8\xff\xe0' + row[key].encode())
        return fixtures

    def test_achievements_fetch_steam_names_and_icons_once(self):
        game = self.game(self.games/'medals', title='Medals')
        self.game(self.games/'plain', title='Plain')
        record = self.root/'achievements'/fnv('medals')
        (record/'unlocked').mkdir(parents=True)  # the game started with the bridge
        (record/'unlocked'/'FIRST'.encode().hex()).write_text('1700000000\n')
        fixtures = self.steam_fixture()
        fetch = f'steam-fixtures:{fixtures},fetch-achievements,wait-achievements'

        # Offline: nothing is recorded, so the game is tried again.
        self.ui(f'steam-fixtures:{self.storage/"nowhere"},fetch-achievements,wait-achievements')
        self.assertFalse((record/'steam.json').exists())

        self.ui(fetch)
        saved = json.loads((record/'steam.json').read_text())
        self.assertEqual((saved['appid'], saved['language'], saved.get('incomplete')), (42, 'english', None))
        self.assertEqual([(a['id'], a['name'], a['hidden'], a['icon'], a['iconLocked']) for a in saved['achievements']],
                         [('FIRST', 'First steps', False, 'aa01.jpg', 'bb01.jpg'),
                          ('ENDING', 'The end', True, 'aa02.jpg', 'bb02.jpg')])
        self.assertEqual(sorted(p.name for p in (record/'icons').iterdir()),
                         ['aa01.jpg', 'aa02.jpg', 'bb01.jpg', 'bb02.jpg'])
        # Only games that use achievements are looked up.
        self.assertFalse((self.root/'achievements'/fnv('plain')).exists())

        page = self.ui(self.to('Medals') + 'cross,draw,down,cross')
        self.assertEqual(page['achievementTotal'], 2)
        self.assertEqual(page['achievements'], [
            {'id': 'FIRST', 'name': 'First steps', 'description': 'Start the game', 'unlocked': True,
             'unlockedAt': 1700000000, 'icon': 'aa01.jpg'},
            {'name': 'Hidden achievement', 'description': '', 'unlocked': False, 'icon': 'aa02.jpg'}])

        # Once recorded, never fetched again on its own.
        stamp = (record/'steam.json').stat().st_mtime_ns
        (fixtures/'page-42.html').write_text('changed')
        self.ui(fetch)
        self.assertEqual((record/'steam.json').stat().st_mtime_ns, stamp)
        # Asked again, a page HardRPG cannot read keeps what it has.
        again = self.ui(self.to('Medals') + f'cross,draw,down,cross,steam-fixtures:{fixtures},square,wait-achievements')
        self.assertEqual(again['message'], 'Could not reach Steam. Try again later.')
        self.assertEqual((record/'steam.json').stat().st_mtime_ns, stamp)

        # A catalog beside Game.ini gives the text; the icons still come from Steam.
        (game/'hardrpg-achievements.json').write_text(json.dumps([{'id': 'FIRST', 'name': 'Own name'}]))
        own = self.ui(self.to('Medals') + 'cross,draw,down,cross')['achievements']
        self.assertEqual((own[0]['name'], own[0]['icon']), ('Own name', 'aa01.jpg'))

    def test_achievements_fetch_retries_icons_and_records_games_without_any(self):
        self.game(self.games/'medals', title='Medals')
        self.game(self.games/'unknown', title='Not on Steam')
        record = self.root/'achievements'/fnv('medals')
        nothing = self.root/'achievements'/fnv('unknown')
        record.mkdir(parents=True)
        nothing.mkdir(parents=True)
        fixtures = self.steam_fixture()
        (fixtures/'bb02.jpg').unlink()
        fetch = f'steam-fixtures:{fixtures},fetch-achievements,wait-achievements'
        self.ui(fetch)
        self.assertTrue(json.loads((record/'steam.json').read_text())['incomplete'])
        # No store match: recorded as none, so it is not searched for again.
        self.assertEqual(json.loads((nothing/'steam.json').read_text())['appid'], 0)
        self.assertEqual(json.loads((nothing/'steam.json').read_text())['achievements'], [])

        # Next time only the missing icon is fetched: the page is not asked for.
        (fixtures/'page-42.html').unlink()
        (fixtures/'bb02.jpg').write_bytes(b'\xff\xd8\xff\xe0late')
        self.ui(fetch)
        saved = json.loads((record/'steam.json').read_text())
        self.assertNotIn('incomplete', saved)
        self.assertEqual(len(saved['achievements']), 2)
        self.assertTrue((record/'icons'/'bb02.jpg').exists())
        # Not an icon: refused.
        self.assertFalse(any(p.suffix == '.part' for p in (record/'icons').iterdir()))

    def test_achievements_page_scrolls_and_updates_from_steam(self):
        self.game(self.games/'medals', title='Medals')
        record = self.root/'achievements'/fnv('medals')
        (record/'unlocked').mkdir(parents=True)
        rows = [{'api_name': f'A{i:02}', 'name': f'Medal {i}', 'description': f'Do thing {i}', 'hidden': False,
                 'icon_achieved': f'a{i:02}.jpg', 'icon_unachieved': f'b{i:02}.jpg'} for i in range(12)]
        for i in (3, 7):
            (record/'unlocked'/f'A{i:02}'.encode().hex()).write_text(f'{1700000000 + i}\n')
        fixtures = self.steam_fixture(rows=rows)
        self.ui(f'steam-fixtures:{fixtures},fetch-achievements,wait-achievements')
        page = self.to('Medals') + 'cross,draw,down,cross'
        state = self.ui(page)
        self.assertEqual([a['id'] for a in state['achievements'][:3]], ['A07', 'A03', 'A00'])
        self.assertEqual(state['achievementScroll'], 0)
        # Down to the last: the list scrolls so it shows.
        last = self.ui(page + ',' + ','.join(['down'] * 13))
        self.assertEqual(last['setting'], 11)
        self.assertGreater(last['achievementScroll'], 0)
        self.assertEqual(self.ui(page + ',r,r,l')['setting'], 4)
        # A tap selects the row under it (the second row of the first section).
        self.assertEqual(self.ui(page + ',touch:400:300')['setting'], 1)
        self.assertEqual(self.ui(page + ',touch:400:150')['setting'], 0)

        # Square looks the game up again: Steam renamed a medal.
        rows[0]['name'] = 'Renamed'
        self.steam_fixture(rows=rows)
        again = self.ui(page + f',steam-fixtures:{fixtures},square,wait-achievements')
        self.assertEqual(again['achievements'][2]['name'], 'Renamed')
        self.assertEqual(again['message'], 'Achievements updated.')
        self.assertEqual(again['page'], self.ui(page)['page'])

    def toast_run(self, touches, times, out=None):
        import zlib
        background = self.storage/'game.png'
        if not background.exists():
            raw = b''.join(b'\0' + bytes((40, 60, 90)) * 960 for _ in range(544))
            chunk = lambda t, d: struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
            background.write_bytes(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', 960, 544, 8, 2, 0, 0, 0)) +
                                   chunk(b'IDAT', zlib.compress(raw)) + chunk(b'IEND', b''))
        spec = self.storage/'toast.json'
        spec.write_text(json.dumps({
            'background': str(background),
            'toasts': [{'name': 'First', 'description': 'One'}, {'name': 'Second', 'description': 'Two'}],
            'touches': [{'t': t, 'x': x, 'y': y, 'down': d} for t, x, y, d in touches],
            'frames': [{'t': t, **({'out': str(out)} if out and t == times[-1] else {})} for t in times]}))
        frames = self.run_binary('--toast-script', spec)['frames']
        return {f['t']: f for f in frames}

    def test_achievement_popup_slides_in_stays_and_leaves_in_turn(self):
        shot = self.storage/'popup.png'
        f = self.toast_run([], [0, 200, 400, 4800, 5000, 5200, 5600, 10900], out=shot)
        self.assertLess(f[0]['y'], 0)                    # starts above the screen
        self.assertTrue(-80 < f[200]['y'] < 30)          # on its way down
        self.assertEqual((f[400]['x'], f[400]['y'], f[400]['alpha']), (254, 12, 1))
        self.assertEqual((f[4800]['name'], f[4800]['y']), ('First', 12))  # a few seconds
        self.assertLess(f[5000]['y'], 12)                # leaving by itself
        self.assertEqual(f[5200]['name'], 'Second')      # then the next one
        self.assertEqual((f[5600]['name'], f[5600]['y']), ('Second', 12))
        self.assertFalse(f[10900]['active'])
        self.assertTrue(shot.exists())

    def test_achievement_popup_swipes_away_and_springs_back(self):
        # Up by 40 px and let go: it goes, the next one comes.
        f = self.toast_run([(1000, 480, 50, True), (1100, 480, 10, True), (1150, 480, 10, False)],
                           [1100, 1300, 1500])
        self.assertTrue(f[1100]['holding'])
        self.assertEqual(f[1100]['y'], 12 - 40)
        self.assertFalse(f[1300]['holding'])
        self.assertEqual(f[1300]['name'], 'First')
        self.assertLess(f[1300]['y'], 12 - 40)
        self.assertEqual(f[1500]['name'], 'Second')
        # Sideways works too.
        f = self.toast_run([(1000, 480, 50, True), (1100, 600, 52, True), (1150, 600, 52, False)], [1300, 1500])
        self.assertGreater(f[1300]['x'], 254 + 120)
        self.assertEqual(f[1500]['name'], 'Second')
        # A short drag settles back, and the time already shown is kept.
        f = self.toast_run([(1000, 480, 50, True), (1300, 490, 58, True), (1600, 490, 58, False)],
                           [1600, 1900, 5500, 6000])
        self.assertEqual((f[1900]['name'], f[1900]['x'], f[1900]['y']), ('First', 254, 12))
        self.assertEqual((f[5500]['name'], f[5500]['y']), ('First', 12))
        self.assertEqual(f[6000]['name'], 'Second')
        # A touch below the card is the game's.
        f = self.toast_run([(1000, 480, 300, True), (1100, 480, 200, True), (1150, 480, 200, False)], [1100, 1300])
        self.assertFalse(f[1100]['holding'])
        self.assertEqual((f[1300]['name'], f[1300]['y']), ('First', 12))

    def test_delete_the_zip_keeps_an_unpacked_game_playable(self):
        zip_path = self.zip(self.games/'freed.zip')
        # Not unpacked yet: no such row, the menu ends at Remove from library.
        self.assertEqual(self.ui(GAME+',scroll:10')['setting'], 9)
        x = self.cmd('launch', zip_path, kind='zip', inner='Wrapper')
        dest = self.root/'cache'/x['path']
        state = self.ui(GAME+',scroll:10,cross')
        self.assertEqual(state['removeQuestion'], [str(zip_path)])
        # No goes back to the menu and keeps the ZIP.
        self.assertEqual(self.ui(GAME+',scroll:10,cross,cross')['page'], self.ui(GAME)['page'])
        self.assertTrue(zip_path.exists())
        state = self.ui(GAME+',scroll:10,cross,down,cross')
        self.assertIn('plays from its unpacked copy', state['message'])
        self.assertTrue(state['homeActive'])
        self.assertFalse(zip_path.exists())
        self.assertTrue(dest.exists())
        self.assertEqual([e['name'] for e in self.cmd('refresh')], ['ZIP game'])
    def test_remove_never_offers_to_delete_a_library_folder(self):
        # A game folder that is itself an extra search folder is only taken off the list.
        outside = self.game(self.storage/'elsewhere'/'Solo', title='Solo game')
        self.cmd('add-search', outside)
        state = self.ui(GAME+',scroll:9,cross')
        self.assertIn('removed from the list', state['message'])
        self.assertTrue((outside/'Game.ini').exists())
    def test_zip_game_asks_to_be_unzipped_when_unpacking_is_off(self):
        # 0.4.0 on the Vita: a ZIP is not unpacked; a copy from an earlier version still plays.
        zip_path = self.zip(self.games/'later.zip', inner='')
        key = fnv('later.zip!/')
        self.assertIn('Unzip it first', self.cmd('launch',zip_path,kind='zip',unpack='no')['error'])
        self.assertEqual(list((self.root/'cache').iterdir()), [])
        self.assertFalse((self.root/'selection.json').exists())
        self.assertEqual(self.cmd('launch',zip_path,kind='zip')['path'], 'zip-'+key)
        (self.root/'selection.json').unlink()
        self.assertEqual(self.cmd('launch',zip_path,kind='zip',unpack='no')['path'], 'zip-'+key)
    def test_zip_cancel_incomplete_cache_and_symlinks(self):
        zip_path = self.zip(self.games/'cancel.zip', inner='')
        key = fnv('cancel.zip!/')
        self.assertIn('cancelled', self.cmd('launch',zip_path,kind='zip',cancel='yes')['error'])
        self.assertEqual(list((self.root/'cache').iterdir()), [])
        self.assertFalse((self.root/'selection.json').exists())
        dest = self.root/'cache'/('zip-'+key); dest.mkdir()
        (dest/'Save01.rvdata2').write_bytes(b'keep')
        self.assertIn('incomplete', self.cmd('launch',zip_path,kind='zip')['error'])
        self.assertEqual((dest/'Save01.rvdata2').read_bytes(),b'keep')
        shutil.rmtree(dest)
        target = self.storage/'protected'; target.mkdir(); (target/'save').write_text('keep')
        dest.with_name(dest.name+'.partial').symlink_to(target, target_is_directory=True)
        self.assertIn('Refusing', self.cmd('launch',zip_path,kind='zip')['error'])
        self.assertEqual((target/'save').read_text(),'keep')

    def test_zip_multiple_games_external_archive_and_unsafe_paths(self):
        collection = self.storage/'zips';collection.mkdir()
        zip_path = self.zip(collection/'multi.zip', 'A',version=1)
        with zipfile.ZipFile(zip_path,'a') as z:
            z.writestr('B/Game.ini','[Game]\nTitle=Second\nLibrary=RGSS201.dll\n')
        self.assertEqual(self.cmd('add',collection),2)
        self.assertEqual({e['rgss'] for e in self.cmd('list')},{1,2})
        self.assertIn('error',self.cmd('launch',zip_path,kind='zip',inner='../A'))
        self.assertIn('error',self.cmd('add',self.storage/'../escape'))
        self.assertFalse((self.storage.parent/'escape').exists())

    def test_missing_rtp_prevents_zip_extraction_and_handoff(self):
        zip_path = self.zip(self.games/'rtp.zip', '', rtp='VXACE')
        x = self.cmd('launch',zip_path,kind='zip')
        self.assertEqual(x['pack'],'RPGVXAce')
        self.assertEqual(list((self.root/'cache').iterdir()),[])
        self.assertFalse((self.root/'selection.json').exists())
        state = self.ui(PLAY)
        self.assertEqual(state['missingRtp'],'RPGVXAce')
        state = self.ui(PLAY+',cross')
        self.assertEqual(state['focus'],1)
        self.assertEqual(state['page'],2)
        self.assertFalse(state['missingRtp'])
        # The sheet's second row goes back to the games.
        state = self.ui(PLAY+',touch:400:203')
        self.assertFalse(state['missingRtp'])
        self.assertTrue(state['homeActive'])
    def test_rtp_default_custom_collection_zip_and_reset(self):
        game = self.game(self.games/'RTP',rtp='RPGVXAce')
        pack = self.pack(self.root/'rtp/RPGVXAce')
        self.assertEqual(self.cmd('rtp-status',pack='RPGVXAce'),'Detected')
        self.assertEqual(self.cmd('launch',game)['rtp'],[dict(path=str(pack),root='')])
        collection = self.storage/'rtps';collection.mkdir()
        moved = collection/'VXACE';pack.rename(moved)
        self.cmd('set-rtp',collection,pack='RPGVXAce')
        self.assertEqual(self.cmd('launch',game)['rtp'],[dict(path=str(moved),root='')])
        zip_path = collection/'RPGVXAce.zip'
        with zipfile.ZipFile(zip_path,'w',zipfile.ZIP_DEFLATED) as z:
            z.writestr('Wrapped/RPGVXAce/Graphics/System/Window.png',b'image')
            z.writestr('Wrapped/RPGVXAce/Audio/SE/Cursor.ogg',b'sound')
        original = zip_path.read_bytes()
        self.cmd('set-rtp',zip_path,pack='RPGVXAce')
        self.assertEqual(self.cmd('launch',game)['rtp'],[dict(path=str(zip_path),root='Wrapped/RPGVXAce')])
        self.assertEqual(list((self.root/'cache').iterdir()),[])
        self.assertEqual(zip_path.read_bytes(),original)
        self.cmd('set-rtp',pack='RPGVXAce')
        self.assertEqual(self.cmd('rtp-status',pack='RPGVXAce'),'Missing')
        self.assertTrue(zip_path.exists())
        self.assertIn('error',self.cmd('set-rtp',collection,pack='Bad'))

    def test_rtp_zip_inspection_mounts_once_and_caches_until_refresh(self):
        pack = self.storage / 'RPGVXAce.zip'
        with zipfile.ZipFile(pack, 'w') as z:
            for i in range(2500):
                z.writestr(f'Wrapped/RPGVXAce/Graphics/System/{i}.png', b'image')
                z.writestr(f'Wrapped/RPGVXAce/Audio/SE/{i}.ogg', b'sound')
        subprocess.check_call([str(self.rtp_probe), str(self.root), str(pack)])

    def test_rename_under_search_does_not_leave_stale_cursor(self):
        for i in range(12): self.game(self.games/f'{i:02}', title=f'Game {i:02}')
        state = self.run_binary('--search', 'Game', '--actions',
            ','.join(['right']*11) + ',' + RENAME + ',' + PLAY, '--rename', 'Other')
        # The renamed game leaves the search; its neighbour takes the focus.
        self.assertTrue(state['launchRequested'])
        self.assertEqual(state['launchingName'], 'Game 10')
        self.assertEqual(len(state['homeEntries']),11)
    def test_error_report_scroll_large_prefix_and_complete_retention(self):
        report=self.root/'last-error.txt'
        report.write_bytes(('error line\n'*4000).encode()+b'bad\xff\0')
        size=report.stat().st_size
        state=self.ui(','.join(['down']*15))
        self.assertEqual(state['errorScroll'],15)
        self.assertGreater(state['errorLines'],12)
        self.assertFalse(report.exists())
        self.assertEqual((self.root/'last-error.txt.prev').stat().st_size,size)
        report.write_text('Ruby backtrace\nscript.rb:15\n')
        self.assertEqual(self.ui('cross')['errorLines'],0)
        self.assertEqual(self.cmd('error'),[])

    def test_error_report_opens_on_exception_and_preserves_full_export(self):
        prefix = ('Reporter: 2 (failure-only)\nCapture runtime: fixture\n'
                  'Game root: ux0:/data/hardrpg/games/Fixture\nRGSS: 3\n' +
                  'Native allocation details\n' * 40 + 'Graphics frame: 321\n')
        failure = ('Exception: NoMethodError\n\n'
                   "undefined method `fixture_method' for nil:NilClass\n\n"
                   'Backtrace:\nScene_Fixture:42:in `update`\n'
                   'Scene_Base:14:in `main`\n\nGame state at exception:\nscene=Fixture\n')
        body = (prefix + failure).encode()
        (self.root/'last-error.txt').write_bytes(body)
        lines = self.cmd('error')
        self.assertEqual(lines[0], 'Exception: NoMethodError')
        self.assertIn('undefined method', lines[2])
        self.assertIn('Scene_Fixture:42:in `update`', lines[:12])
        self.assertGreater(lines.index('Reporter: 2 (failure-only)'),
                           lines.index('Scene_Base:14:in `main`'))
        self.assertEqual((self.root/'last-error.txt.prev').read_bytes(), body)
        state = self.ui(SETTINGS+',down,down,down,cross,cross,square')
        self.assertEqual(state['errorScroll'], 0)
        exported = list((self.root/'reports').glob('error-*.txt'))
        self.assertEqual(len(exported), 1)
        self.assertTrue(exported[0].read_bytes().endswith(body))
        archived = list((self.root/'errors').glob('*.txt'))
        self.assertEqual(len(archived), 1)
        self.assertEqual(archived[0].read_bytes(), body)

    def test_error_report_prioritizes_older_and_message_box_reports(self):
        prefix = 'Game root: fixture\r\nRGSS: 3\r\n' + 'Memory details\r\n' * 20
        reports = [
            ('Exception: RuntimeError\r\n\r\nFallo de prueba\r\n\r\n'
             'Backtrace:\r\nEscena_ñ:17\r\n', 'Exception: RuntimeError'),
            ('Graphics frame: 12\r\n\r\nThe game closed after showing this message.\r\n'
             'It was a Windows message box, which the Vita cannot display.\r\n\r\n'
             'Fixture error\r\n\r\nMissing fixture file\r\n',
             'The game closed after showing this message.'),
        ]
        for failure, first in reports:
            with self.subTest(first=first):
                body = (prefix + failure).encode()
                (self.root/'last-error.txt').write_bytes(body)
                lines = self.cmd('error')
                self.assertEqual(lines[0], first)
                self.assertIn('Game root: fixture', lines)
                self.assertNotIn('\r', ''.join(lines))
                self.assertEqual((self.root/'last-error.txt.prev').read_bytes(), body)

    def test_export_error_report_preserves_complete_trace_and_previous_exports(self):
        body = ('Errno::ENOENT\nGraphics/System/Balloon\n' + 'script.rb:10\n' * 4000).encode()
        (self.root/'last-error.txt').write_bytes(body)
        state = self.ui('square,square')
        reports = sorted((self.root/'reports').glob('error-*.txt'))
        self.assertEqual(len(reports),2)
        for report in reports:
            exported = report.read_bytes()
            self.assertIn(b'HardRPG '+VERSION.encode(),exported)
            self.assertTrue(exported.endswith(body))
        self.assertEqual((self.root/'last-error.txt.prev').read_bytes(),body)
        self.assertGreater(state['errorLines'],12)
        self.assertIn(str(reports[-1]),state['message'])
        # The report remains accessible after dismissal or another app launch.
        state = self.ui(SETTINGS+',down,down,down,cross,cross')
        self.assertGreater(state['errorLines'],12)
        self.assertEqual(len(list((self.root/'reports').glob('error-*.txt'))),2)
    def test_error_export_failure_keeps_error_screen_and_reports_reason(self):
        (self.root/'last-error.txt').write_text('Backtrace: script.rb:10\n')
        (self.root/'reports').write_text('occupied')
        state = self.ui('square')
        self.assertGreater(state['errorLines'],0)
        self.assertIn('Cannot create folder',state['message'])
        self.assertEqual((self.root/'reports').read_text(),'occupied')
        state = self.ui(SETTINGS+',down,down,down,cross,cross,circle')
        self.assertEqual(state['errorLines'],0)
        self.assertEqual(state['page'],4)
    def test_corrupt_settings_leave_navigation_usable(self):
        (self.root/'rtp-paths.txt').write_bytes(b'x'*524289)
        state=self.ui(SETTINGS+',down,cross',self.storage/'bad-rtp.png')
        self.assertEqual(state['page'],0)
        self.assertIn('large',state['message'])
        state=self.ui(SETTINGS+',down,cross,circle,right')
        self.assertTrue(state['homeActive'])
        self.assertEqual(state['focus'],0)
        (self.root/'game-folders.txt').write_bytes(b'x'*65537)
        state=self.ui(SETTINGS+',down,down,cross',self.storage/'bad-folders.png')
        self.assertEqual(state['page'],0)
        self.assertIn('large',state['message'])
        (self.root/'launcher-config.json').write_text('{broken')
        state=self.ui(SETTINGS+',cross',self.storage/'bad-display.png')
        self.assertEqual(state['page'],0)
        self.assertTrue(state['message'])
    def test_production_gles_presenter_on_host(self):
        boot=self.storage/'gles';boot.mkdir()
        app=boot/'app0:';app.mkdir()
        shutil.copy2(ROOT/'assets/liberation.ttf',app/'font.ttf')
        (boot/'ux0:/data').mkdir(parents=True)
        env={**os.environ,'SDL_VIDEODRIVER':'offscreen','LIBGL_ALWAYS_SOFTWARE':'1'}
        subprocess.run([str(BINARY),'--runtime-smoke'],cwd=boot,env=env,check=True,
            stdout=subprocess.DEVNULL,stderr=subprocess.PIPE,timeout=15)

    def test_native_boot_gate_and_pinned_game_behavior(self):
        boot=self.storage/'boot';boot.mkdir()
        app=boot/'app0:';app.mkdir();conf=app/'mkxp.json';conf.write_text('{}')
        pick=boot/'ux0:/data/hardrpg/selection.json';pick.parent.mkdir(parents=True)
        def check(*args):
            return json.loads(subprocess.check_output([str(BINARY),'--boot-check',*args],cwd=boot,text=True))
        self.assertTrue(check())
        self.assertTrue(check('--hardrpg-return'))
        self.assertTrue(check('--hardrpg-play'))
        selection=dict(source='games',path='Game',config=fnv('Game'),rgss=3,rtp=[])
        pick.write_text(json.dumps(selection))
        self.assertTrue(check())
        self.assertTrue(check('--hardrpg-return'))
        self.assertFalse(check('--hardrpg-play'))
        self.assertEqual(json.loads(pick.read_text()),selection)
        for update in ({'source':'invalid'},{'path':'../escape'},{'config':'bad'},
                       {'rgss':4},{'rtp':[{'path':'ux0:/../bad','root':''}]},
                       {'source':'cache','path':'bad'}):
            pick.write_text(json.dumps({**selection,**update}))
            self.assertTrue(check('--hardrpg-play'))
        pick.write_text('invalid')
        self.assertTrue(check('--hardrpg-play'))
        conf.write_text('{gameFolder:"ux0:/some/game"}')
        self.assertFalse(check())
        conf.write_text('{customScript:"play.rb"}')
        self.assertFalse(check())

    def test_interface_navigation_browser_settings_and_exit(self):
        for i in range(14): self.game(self.games/f'{i:02}',title=f'Game {i:02}')
        self.assertEqual(self.ui(','.join(['right']*12))['homeTarget'],12)
        # The top bar: the gear opens Settings, the info icon About.
        state=self.ui(SETTINGS)
        self.assertEqual((state['focus'],state['page'],state['setting']),(1,0,0))
        self.assertEqual(self.ui('touch:925:31')['focus'],1)
        self.assertEqual(self.ui(ABOUT)['focus'],2)
        self.assertEqual(self.ui('touch:725:31')['focus'],2)
        state=self.ui(ABOUT+',circle')
        self.assertTrue(state['homeActive'])
        # Triangle in About opens the support page; Circle goes back to About.
        state=self.ui(ABOUT+',triangle')
        self.assertTrue(state['releaseIsSupport'])
        state=self.ui(ABOUT+',triangle,circle')
        self.assertEqual((state['releaseIsSupport'],state['focus']),(False,2))
        # Exit is the last settings row; Circle leaves Settings instead.
        self.assertTrue(self.ui(SETTINGS+',up,cross')['exitRequested'])
        state=self.ui(SETTINGS+',up,circle')
        self.assertFalse(state['exitRequested'])
        self.assertTrue(state['homeActive'])
        # Add games: Start, or the toolbar button.
        state=self.ui('start')
        self.assertEqual(state['browserPath'],str(self.storage)+'/')
        self.assertEqual(self.ui('up,left,left,cross')['browserPath'],str(self.storage)+'/')
        self.assertEqual(self.ui('start,cross')['browserPath'],str(self.root))
        state=self.ui('start,start')
        self.assertFalse(state['browserOpen'])
        self.assertTrue(state['homeActive'])
        state=self.ui(SETTINGS+',down,down,cross')
        self.assertEqual(state['page'],3)
    def test_focus_moves_between_shelf_toolbar_and_top_bar(self):
        self.game(self.games/'A',title='Ao Oni')
        state=self.ui('')
        self.assertEqual((state['homeZone'],state['homeTarget']),(0,0))
        state=self.ui('up')
        self.assertEqual(state['homeZone'],1)
        self.assertFalse(state['launchRequested'])
        self.assertEqual(self.ui('up,up')['homeZone'],2)
        self.assertEqual(self.ui('up,down')['homeZone'],0)
        self.assertEqual(self.ui('up,up,down,down')['homeZone'],0)
        # Settings opens on its first row; Down moves the focus to the second.
        self.assertEqual(self.ui(SETTINGS)['setting'],0)
        self.assertEqual(self.ui(SETTINGS+',down')['setting'],1)
    def test_display_name_survives_refresh_without_changing_game_or_save_identity(self):
        game=self.game(self.games/'Witch-ver-1.09a',2,'The Witchs House ver 1.09a F5')
        save=game/'Save01.rvdata';save.write_bytes(b'original save')
        before=self.cmd('list')[0]
        ini=(game/'Game.ini').read_bytes()
        self.cmd('rename',game,name='The Witch’s House')
        after=self.cmd('list')[0]
        self.assertEqual(after['name'],'The Witch’s House')
        for key in ['path','inner','config','kind','rgss']:
            self.assertEqual(before[key],after[key])
        self.assertEqual((game/'Game.ini').read_bytes(),ini)
        self.assertEqual(save.read_bytes(),b'original save')
        self.assertEqual(self.cmd('refresh')[0]['name'],'The Witch’s House')
        self.cmd('rename',game,name='  ')
        self.assertEqual(self.cmd('list')[0]['name'],before['name'])
        for bad in ['a\nb','a\x00b','a'*129]:
            self.assertIn('error',self.cmd('rename',game,name=bad))
        self.assertEqual(self.cmd('list')[0]['name'],before['name'])

    def test_display_name_external_zip_and_keyboard_cancel(self):
        external=self.game(self.storage/'external/Game',title='Original')
        self.cmd('add',external)
        out=self.run_binary('--actions',RENAME,'--rename','Renamed')
        self.assertEqual(out['homeEntries'][out['homeTarget']]['name'],'Renamed')
        self.assertFalse(out['launchRequested'])
        before=(self.root/'game-names.json').read_bytes()
        self.run_binary('--actions',RENAME,'--rename','--cancel')
        self.assertEqual((self.root/'game-names.json').read_bytes(),before)
        zip_path=self.zip(self.games/'wrapped.zip')
        content=zip_path.read_bytes()
        self.cmd('rename',zip_path,kind='zip',name='Mogeko Castle')
        listing=self.cmd('list')
        self.assertEqual(next(e for e in listing if e['kind']=='zip')['name'],'Mogeko Castle')
        self.assertEqual(zip_path.read_bytes(),content)
        self.assertEqual(list((self.root/'cache').iterdir()),[])
        (self.root/'game-names.json').write_text('{broken')
        self.assertTrue(self.ui()['entries'])
        self.assertIn('error',self.cmd('rename',external,name='New'))
        self.assertEqual((self.root/'game-names.json').read_text(),'{broken')
    def test_controls_saved_per_game_survive_rename_without_modifying_game(self):
        g=self.game(self.games/'controls',title='Controls fixture')
        save=g/'Save01.rvdata2';save.write_bytes(b'preserve save')
        state=self.ui(GAME+',cross')
        self.assertEqual(state['page'],6)
        self.assertFalse(state['controls']['enabled'])
        state=self.ui(GAME+',cross,cross,scroll:14,cross,right')
        self.assertTrue(state['controls']['enabled'])
        self.assertEqual(state['controls']['front'],1)
        self.assertFalse(state['launchRequested'])
        self.cmd('rename',g,name='Renamed fixture')
        state=self.ui(GAME+',cross')
        self.assertTrue(state['controls']['enabled'])
        self.assertEqual(state['controls']['front'],1)
        self.assertEqual(save.read_bytes(),b'preserve save')
        self.assertEqual(len(list((self.root/'controls').glob('*.json'))),1)
        state=self.ui(GAME+',cross,scroll:17,cross,cross,circle')
        self.assertFalse(state['controlsTesting'])
        self.assertFalse(state['launchRequested'])
        state=self.ui(GAME+',cross,scroll:18,cross')
        self.assertFalse(state['controls']['enabled'])

    def test_controls_picture_moves_by_direction(self):
        self.game(self.games/'pic',title='Picture fixture')
        at = lambda keys: self.ui(GAME+',cross'+keys)['setting']
        self.assertEqual(at(''), 0)                         # Custom controls, bottom left
        self.assertEqual(at(',up'), 8)                      # the D-pad's Down label above it
        self.assertEqual(at(',up,right'), 14)               # the screen beside it
        self.assertEqual(at(',up,right,right'), 1)          # then the Cross label
        self.assertEqual(at(',right'), 13)                  # pills go left and right
        # Cross on a button's label opens the picker; on the screen, its zones.
        self.assertTrue(self.ui(GAME+',cross,up,up,cross')['controlPicking'])
        self.assertEqual(self.ui(GAME+',cross,up,right,cross')['controlsPad'], 1)
        # A tap focuses a label; a second tap opens it.
        self.assertEqual(self.ui(GAME+',cross,touch:850:300')['setting'], 1)
        self.assertTrue(self.ui(GAME+',cross,touch:850:300,touch:850:300')['controlPicking'])

    def test_right_stick_mirrors_and_maps(self):
        self.game(self.games/'stick',title='Stick fixture')
        profile=lambda: json.loads(next((self.root/'controls').glob('*.json')).read_text())
        # Its label sits under Cross; it mirrors the left stick until changed.
        state=self.ui(GAME+',cross,touch:850:340')
        self.assertEqual(state['setting'], 19)
        self.assertEqual(state['controls']['rightStick'], 0)
        self.assertEqual(state['controls']['rightDirs'], [8, 2, 4, 6])
        # A second tap opens the sticks page on the right stick's mode.
        state=self.ui(GAME+',cross,touch:850:340,touch:850:340')
        self.assertTrue(state['controlsAdvanced'])
        self.assertEqual(state['setting'], 0)
        # Right: the mouse pointer; saved, with the old flag for older builds.
        self.ui(GAME+',cross,touch:850:340,touch:850:340,right')
        self.assertEqual((profile()['rightStick'], profile()['rightPointer']), (1, True))
        # Mapping a direction sets the stick back to mapped directions.
        state=self.ui(GAME+',cross,touch:850:340,touch:850:340,down,cross'+',right'*4+',cross')
        self.assertEqual(profile()['rightStick'], 0)
        self.assertEqual(profile()['rightDirs'][0], 13)     # Up now confirms
        # Square mirrors the left stick again; Circle goes back to its label.
        state=self.ui(GAME+',cross,touch:850:340,touch:850:340,down,square,circle')
        self.assertEqual(profile()['rightDirs'], [8, 2, 4, 6])
        self.assertEqual((state['controlsAdvanced'], state['setting']), (False, 19))

    def test_buttons_and_touch_zones_map_to_keys(self):
        self.game(self.games/'keys',title='Keys fixture')
        profile=lambda: json.loads(next((self.root/'controls').glob('*.json')).read_text())
        # Cross row: the picker opens; a key from the keyboard rows replaces Confirm.
        self.assertTrue(self.ui(GAME+',cross,scroll:1,cross')['controlPicking'])
        state=self.ui(GAME+',cross,scroll:1,cross,down,down,down,down,right,right,cross')
        self.assertFalse(state['controlPicking'])
        key=state['controls']['buttons'][0]
        self.assertGreaterEqual(key,1000)                  # a keyboard key, not an RPG Maker action
        self.assertTrue(state['controls']['enabled'])       # mapping turns custom controls on
        self.assertEqual(profile()['buttons'][0],key)
        # Circle leaves the picker without changing the mapping.
        state=self.ui(GAME+',cross,scroll:2,cross,down,down,circle')
        self.assertFalse(state['controlPicking'])
        self.assertEqual(state['controls']['buttons'][1],12)
        # A saved key outside the offered set is refused on reading.
        path=next((self.root/'controls').glob('*.json'))
        saved=profile();saved['buttons'][0]=1003
        path.write_text(json.dumps(saved))
        self.assertEqual(self.ui(GAME+',cross')['controls']['buttons'][0],13)
        saved['buttons'][0]=key
        path.write_text(json.dumps(saved))
        # Front screen: invisible corners, each mapped like a button.
        state=self.ui(GAME+',cross,scroll:14,cross'+',right'*6+',down,cross,down,down,cross')
        self.assertEqual(state['controls']['front'],6)
        self.assertGreaterEqual(state['controls']['frontLeft'],1000)
        # Rear pad: its own corners.
        state=self.ui(GAME+',cross,scroll:15,cross,right,right,right,down,down,down,cross,down,down,down,cross')
        self.assertEqual(state['controls']['rear'],3)
        self.assertGreaterEqual(state['controls']['rearBottomLeft'],1000)
        # Tap to walk needs the screen, so it clears the front zones.
        state=self.ui(GAME+',cross,scroll:13,cross')
        self.assertTrue(state['controls']['tapToWalk'])
        self.assertEqual(state['controls']['front'],0)

    def test_corrupt_control_profile_does_not_launch_or_overwrite(self):
        self.game(self.games/'controls')
        self.ui(GAME+',cross,cross')
        path=next((self.root/'controls').glob('*.json'))
        path.write_text('{broken')
        state=self.ui(GAME+',cross')
        self.assertFalse(state['launchRequested'])
        self.assertFalse(state['controls']['enabled'])
        self.assertEqual(path.read_text(),'{broken')

    def test_triangle_binds_game_menu_and_returns_to_same_highlight(self):
        self.game(self.games/'a',title='A game')
        target=self.game(self.games/'b',title='B game')
        # Triangle opens the options menu; Game settings is its fourth row.
        state=self.ui('right,triangle')
        self.assertEqual(state['homePanel'],2)
        self.assertFalse(state['gameOptions'])
        self.assertEqual(self.ui('right,triangle,circle')['homePanel'],0)
        state=self.ui('right,'+GAME)
        self.assertTrue(state['gameOptions'])
        self.assertEqual(state['configuredGame'],'B game')
        self.assertEqual(state['page'],8)
        self.assertFalse(state['launchRequested'])
        state=self.ui('right,'+GAME+',cross,cross,scroll:14,cross,right,right')
        self.assertEqual(state['configuredGame'],'B game')
        self.assertEqual(state['controls']['front'],2)
        profile=self.root/'controls'/f"{state['gameConfigKey']}.json"
        self.assertTrue(json.loads(profile.read_text())['enabled'])
        self.assertEqual(len(list((self.root/'controls').glob('*.json'))),1)
        state=self.ui('right,'+GAME+',cross,circle,circle')
        self.assertFalse(state['gameOptions'])
        self.assertTrue(state['homeActive'])
        self.assertEqual(state['homeTarget'],1)
        self.assertEqual(state['homeEntries'][state['homeTarget']]['name'],'B game')
        self.assertFalse(state['launchRequested'])
        # The Add games card has no options menu.
        self.assertEqual(self.ui('right,right,triangle')['homePanel'],0)
        # Home's own buttons do nothing inside the game settings.
        state=self.ui(GAME+',left,r,select,start')
        self.assertEqual(state['configuredGame'],'A game')
        self.assertEqual(state['engineFilter'],0)
        self.assertFalse(state['browserOpen'])
    def test_game_menu_settings_are_isolated_and_reset_to_global_defaults(self):
        a=self.game(self.games/'a',title='A game')
        self.game(self.games/'b',title='B game')
        save=a/'Save01.rvdata2';save.write_bytes(b'unchanged save')
        global_file=self.root/'launcher-config.json'
        global_file.write_text(json.dumps({'smoothScaling':1,'preloadScript':['keep.rb']}))
        state=self.ui(GAME)
        config=self.root/'config'/f"{state['gameConfigKey']}.json"
        config.write_text(json.dumps({'customScript':'keep.rb','frameSkip':False}))
        self.ui(GAME+',down,cross,down,down,cross')
        values=json.loads(config.read_text())
        self.assertEqual(values['smoothScaling'],0)
        self.assertEqual(values['smoothScalingDown'],0)
        self.assertEqual(values['customScript'],'keep.rb')
        self.assertFalse(values['frameSkip'])
        other=self.ui('right,'+GAME+',down,cross')
        self.assertEqual(other['gameSettings']['smoothScaling'],1)
        self.ui(GAME+',down,cross,down,down,square')
        self.assertNotIn('smoothScaling',json.loads(config.read_text()))
        self.assertNotIn('smoothScalingDown',json.loads(config.read_text()))
        self.ui(GAME+',down,down,cross,down,down,cross')
        self.assertTrue(json.loads(config.read_text())['midiReverb'])
        # Volume boost, the Audio page's first row, is saved for the game only.
        self.ui(GAME+',down,down,cross,right,right,right')
        self.assertEqual(json.loads(config.read_text())['audioBoost'],200)
        self.ui(GAME+',down,down,cross,square')
        self.assertNotIn('audioBoost',json.loads(config.read_text()))
        self.ui(GAME+',down,down,down,cross,cross')
        self.assertEqual(json.loads(config.read_text())['performanceMetrics'],1)
        self.assertEqual(json.loads(global_file.read_text()),{'smoothScaling':1,'preloadScript':['keep.rb']})
        self.assertEqual(save.read_bytes(),b'unchanged save')
        config.write_text('{broken')
        state=self.ui(GAME)
        self.assertFalse(state['gameOptions'])
        self.assertEqual(config.read_text(),'{broken')
        self.assertFalse(state['launchRequested'])

    def test_wrapped_zip_game_menu_uses_launch_config_identity_without_extracting(self):
        path=self.zip(self.games/'probe.zip',inner='Wrapper/Nested')
        before=path.read_bytes()
        state=self.ui(GAME+',cross,cross')
        self.assertEqual(state['configuredGame'],'ZIP game')
        self.assertTrue(state['controls']['enabled'])
        direct=self.cmd('game',path,kind='zip',inner='Wrapper/Nested')[0]
        self.assertEqual(state['gameConfigKey'],direct['config'])
        self.assertEqual(path.read_bytes(),before)
        self.assertEqual(list((self.root/'cache').iterdir()),[])
        self.assertFalse(state['launchRequested'])
        self.ui(GAME+',scroll:8,cross')
        selection=json.loads((self.root/'selection.json').read_text())
        self.assertEqual(selection['config'],direct['config'])
        self.assertTrue(self.ui(GAME+',scroll:8,cross')['launchRequested'])

    def test_game_menu_touch_and_rename_preserve_selected_context(self):
        self.game(self.games/'a',title='A game')
        self.game(self.games/'b',title='B game')
        # Options menu rows by touch: the fourth is Game settings.
        state=self.ui('right,triangle,touch:700:340')
        self.assertTrue(state['gameOptions'])
        self.assertEqual(state['configuredGame'],'B game')
        state=self.ui('right,'+GAME+',touch:220:160')
        self.assertEqual(state['page'],6)
        state=self.ui('right,'+GAME+',scroll:5,cross')
        self.assertFalse(state['launchRequested'])
        state=self.run_binary('--actions','right,'+GAME+',scroll:5,cross','--rename','Renamed')
        self.assertEqual(state['configuredGame'],'Renamed')
        self.assertTrue(state['gameOptions'])
        state=self.run_binary('--actions','right,'+GAME+',scroll:5,cross,circle','--rename','New title')
        self.assertEqual(state['homeEntries'][state['homeTarget']]['name'],'New title')
        # Renamed from the options menu, the game keeps the focus even when
        # sorting by name moves it.
        state=self.run_binary('--actions','up,cross,'+'down,'*10+'cross,circle,down,'+RENAME,
                              '--rename','Zebra')
        self.assertEqual([e['name'] for e in state['homeEntries']],['New title','Zebra'])
        self.assertEqual(state['homeTarget'],1)
    def test_library_scans_added_games_and_external_folders_on_each_boot(self):
        self.assertEqual(self.ui()['entries'],[])
        self.game(self.games/'added',title='Added at next boot')
        self.assertEqual(self.ui()['entries'][0]['name'],'Added at next boot')
        outside=self.storage/'external';outside.mkdir()
        self.cmd('add-search',outside)
        self.game(outside/'later',title='External added later')
        self.assertIn('External added later',[e['name'] for e in self.ui()['entries']])

    def test_game_menu_missing_rtp_and_browser_return_keep_games_context(self):
        self.game(self.games/'rtp',title='RTP fixture',rtp='RPGVXAce')
        state=self.ui(GAME+',scroll:8,cross')
        self.assertEqual(state['missingRtp'],'RPGVXAce')
        self.assertFalse(state['launchRequested'])
        state=self.ui(GAME+',scroll:8,cross,cross,circle,circle')
        self.assertFalse(state['gameOptions'])
        self.assertTrue(state['homeActive'])
        self.assertEqual(state['homeTarget'],0)
        state=self.ui(GAME+',scroll:4,cross,cross,start,circle,circle')
        self.assertFalse(state['gameOptions'])
        self.assertFalse(state['browserOpen'])
        self.assertTrue(state['homeActive'])
    def test_release_notices_are_version_ordered_scrollable_and_dismissible(self):
        newer=next_tag(VERSION_TAG)
        release={'draft':False,'prerelease':True,'tag_name':newer,
            'name':'Next Alpha','body':'\n'.join('Change '+str(i) for i in range(30)),
            'html_url':'https://github.com/Asukate/mkxp-z-vita/releases/tag/'+newer}
        fixture=self.storage/'releases.json';fixture.write_text(json.dumps([release]))
        state=self.run_binary('--release-fixture',fixture,'--actions','down,down')
        self.assertEqual(state['releaseTag'],newer)
        self.assertGreater(state['releaseLines'],30)
        self.assertEqual(state['releaseScroll'],2)
        state=self.run_binary('--release-fixture',fixture,'--actions','cross')
        self.assertEqual(state['releaseLines'],0)
        self.assertFalse(state['launchRequested'])
        release['tag_name']=VERSION_TAG;fixture.write_text(json.dumps([release]))
        self.assertEqual(self.run_binary('--release-fixture',fixture)['releaseLines'],0)

    def test_whats_new_shows_once_after_an_update_and_keeps_a_newer_release_waiting(self):
        prefs=self.root/'launcher-preferences.json'
        # A player updating from an older version: the news shows once.
        prefs.write_text('{"homeView": "list", "welcomeSeen": true}')
        state=self.run_binary('--offer-news','1')
        self.assertTrue(state['releaseIsNews'])
        self.assertEqual(state['releaseTag'],VERSION_TAG)
        self.assertGreater(state['releaseLines'],0)
        self.assertEqual(json.loads(prefs.read_text())['newsSeen'],VERSION_TAG)
        self.assertFalse(self.run_binary('--offer-news','1')['releaseIsNews'])
        # A newer release found meanwhile shows after the news is closed.
        prefs.write_text('{"homeView": "list", "welcomeSeen": true}')
        newer=next_tag(VERSION_TAG)
        release={'draft':False,'prerelease':True,'tag_name':newer,'name':'Next Alpha','body':'Change',
            'html_url':'https://github.com/Asukate/mkxp-z-vita/releases/tag/'+newer}
        fixture=self.storage/'releases.json';fixture.write_text(json.dumps([release]))
        state=self.run_binary('--offer-news','1','--release-fixture',fixture)
        self.assertTrue(state['releaseIsNews'])
        prefs.write_text('{"homeView": "list", "welcomeSeen": true}')
        # Closing the news shows the support page once; the newer release
        # waits behind it too.
        state=self.run_binary('--offer-news','1','--release-fixture',fixture,'--actions','cross')
        self.assertFalse(state['releaseIsNews'])
        self.assertTrue(state['releaseIsSupport'])
        prefs.write_text('{"homeView": "list", "welcomeSeen": true}')
        state=self.run_binary('--offer-news','1','--release-fixture',fixture,'--actions','cross,cross')
        self.assertFalse(state['releaseIsSupport'])
        self.assertEqual(state['releaseTag'],newer)
        self.assertGreater(state['releaseLines'],0)
        # A first start (the welcome guide) is not an update: no news.
        prefs.unlink()
        state=self.run_binary('--welcome','auto','--actions','start','--offer-news','1')
        self.assertTrue(state['welcomeSeen'])
        self.assertEqual(state['newsSeen'],VERSION_TAG)

    def test_startup_release_check_setting_persists(self):
        state=self.ui(SETTINGS+',down,down,down,down,down,cross,cross')
        self.assertEqual(state['page'],7)
        self.assertFalse(state['automaticUpdates'])
        self.assertFalse(self.ui()['automaticUpdates'])
        # The gear, then the sixth row twice, then the switch on that page.
        state=self.ui('touch:925:31,touch:220:390,touch:220:390,touch:220:160')
        self.assertEqual(state['page'],7)
        self.assertTrue(state['automaticUpdates'])
        # The brand in the top bar goes home.
        self.assertTrue(self.ui('touch:925:31,touch:100:31')['homeActive'])

if __name__ == '__main__':
    unittest.main(verbosity=2)
