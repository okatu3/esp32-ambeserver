# Builds hosts/JARL_Repeaters.txt (the destinations for RS-MS3W, UR "/JP4YEFA") from JARL's D-STAR repeater list:
#   https://www.jarl.com/d-star/replist.pdf
# Run: python make_jarl_list.py replist.pdf   (needs pdftotext from xpdf/poppler; -table keeps the rows together)
# Only callsign, module, area, location, voice frequency and network mark are kept; the contact names, phone numbers
# and gateway addresses in the PDF are left out on purpose.
# Modules (JARL): the PDF marks the second and third module of a site, "(B)" and "(C)"; an unmarked voice frequency is
# A - also 1200 MHz when the site has no 430 MHz ("430MHz または 1200MHz 単独の場合は 1200MHz でも A").
import os
import re
import subprocess
import sys

ROW = re.compile(r'^\s*(\d+)\s+(\S+)\s+(J[A-Z0-9]{3,5})\s+(\S+)\s+(.*)$')
FREQ = re.compile(r'(\d+\.\d+)\s*(GHz)?\s*(\([ABC]\))?')


def band(freq, ghz):
    f = float(freq)
    return 'G' if ghz or f > 5000 else ('430' if 430 <= f < 440 else ('1200' if 1240 <= f < 1300 else None))


def voices(text):
    """the voice frequencies of a row's tail (or of a continuation line) -> [(band, mark or None, 'freq text')]"""
    out = []
    for m in FREQ.finditer(text):
        freq, ghz, mark = m.group(1), m.group(2), m.group(3)
        if re.match(r'^\d+\.\d+\.\d+', text[m.start():]):      # an IP address, not a frequency
            break
        b = band(freq, ghz)
        if b:
            out.append((b, mark[1] if mark else None, freq + (' GHz' if ghz else ' MHz')))
    return out


def modules(v):
    """one station's voice frequencies -> [(module, freq text)]: a mark wins; unmarked 430 MHz = A; unmarked 1200 MHz
    = B if the station also has 430 MHz, else A (JP3YHF has both but no mark); unmarked 10 GHz = C if there is more."""
    has430 = any(b == '430' for b, _, _ in v)
    out = []
    for b, mark, f in v:
        if mark:
            mod = mark
        elif b == '430':
            mod = 'A'
        elif b == '1200':
            mod = 'B' if has430 else 'A'
        else:
            mod = 'C' if len(v) > 1 else 'A'
        out.append((mod, f))
    return out


def main():
    pdf = sys.argv[1]
    txt = subprocess.run(['pdftotext', '-table', '-enc', 'UTF-8', pdf, '-'], capture_output=True,
                         check=True).stdout.decode('utf-8')
    txt = txt.replace('Ø', '0').replace('ø', '0')            # area 0 is printed with a slashed zero (JPØYDY)
    date = re.search(r'(\d{4})年(\d{1,2})月(\d{1,2})日現在', txt)
    area, last, rows = '', None, []
    for line in txt.splitlines():
        a = re.search(r'★\s*([０-９0-9]+)\s*エリア', line)
        if a:
            area = a.group(1).translate(str.maketrans('０１２３４５６７８９', '0123456789'))
            continue
        m = ROW.match(line)
        if m:
            _, place, call, _data, tail = m.groups()
            tail = re.split(r'\s(\d+\.\d+\.\d+\.\d+)\s', ' ' + tail + ' ')[0]      # stop before the gateway address
            net = '◎' if '◎' in tail else ('○' if '○' in tail else '')
            last = {'call': call, 'area': area, 'place': place, 'net': net, 'v': voices(tail)}
            rows.append(last)
        elif last and line.strip() and re.match(r'^\s+\d+\.\d+', line) and not re.search(r'\d+\.\d+\.\d+\.\d+', line):
            last['v'] += voices(line)                                # another voice frequency of the same station
    out = ['# JARL D-STAR repeaters (destinations for RS-MS3W: UR "/" + callsign + module in the 8th character)',
           '# from https://www.jarl.com/d-star/replist.pdf' +
           (f' ({date.group(1)}-{int(date.group(2)):02d}-{int(date.group(3)):02d})' if date else ''),
           '# callsign<TAB>module<TAB>area<TAB>location<TAB>voice frequency<TAB>network (◎ connected)']
    n = 0
    for r in rows:
        seen = set()
        for mod, freq in modules(r['v']):
            if mod in seen:
                continue
            seen.add(mod)
            out.append('\t'.join([r['call'], mod, r['area'], r['place'], freq, r['net']]))
            n += 1
    dst = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'hosts', 'JARL_Repeaters.txt')
    with open(dst, 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(out) + '\n')
    print(f'{len(rows)} stations, {n} destinations -> {dst}')


if __name__ == '__main__':
    main()
