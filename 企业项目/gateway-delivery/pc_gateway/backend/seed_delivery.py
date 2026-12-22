"""Populate bundled firmware only. Existing business history is never deleted."""
from pathlib import Path
import argparse,hashlib,json,shutil
from app.database import Database

def seed(project_root: Path, data_dir: Path | None = None):
    project_root=project_root.resolve()
    data_dir=(data_dir or project_root/'pc_gateway/data').resolve()
    catalog=json.loads((project_root/'firmware/releases.json').read_text(encoding='utf-8'))
    firmware_dir=data_dir/'firmware'; firmware_dir.mkdir(parents=True,exist_ok=True)
    (data_dir/'audio').mkdir(exist_ok=True)
    db=Database(data_dir/'gateway.sqlite3'); db.initialize()
    for item in catalog['releases']:
        source=(project_root/'firmware'/item['file']).resolve()
        if source.parent != (project_root/'firmware').resolve(): raise ValueError('Invalid bundled firmware path')
        content=source.read_bytes()
        if len(content)!=item['size'] or hashlib.sha256(content).hexdigest()!=item['sha256']:
            raise ValueError('Bundled firmware integrity check failed: '+item['file'])
        destination=firmware_dir/item['file']
        if not destination.exists() or hashlib.sha256(destination.read_bytes()).hexdigest()!=item['sha256']:
            shutil.copy2(source,destination)
        with db.connect() as conn:
            row=conn.execute('SELECT id FROM firmwares WHERE sha256=?',(item['sha256'],)).fetchone()
            if row:
                conn.execute('UPDATE firmwares SET path=? WHERE id=?',(str(destination),row['id']))
        if not row:
            db.insert_firmware(version=item['version'],target=item['target'],size=item['size'],sha256=item['sha256'],path=destination)
    return db

if __name__=='__main__':
    parser=argparse.ArgumentParser(); parser.add_argument('--data-dir',type=Path)
    args=parser.parse_args()
    seed(Path(__file__).resolve().parents[2],args.data_dir)
    print('[setup] Bundled firmware is ready; existing history was preserved.')
