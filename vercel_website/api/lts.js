const fs = require('fs');
const path = require('path');

module.exports = async (req, res) => {
  res.setHeader('Access-Control-Allow-Origin', '*');
  res.setHeader('Access-Control-Allow-Methods', 'GET,OPTIONS');
  res.setHeader('Cache-Control', 'public, max-age=3600');
  if (req.method === 'OPTIONS') return res.status(204).end();

  try {
    const manifestPath = path.join(process.cwd(), 'lts', 'lts_manifest.json');
    const raw = fs.readFileSync(manifestPath, 'utf8');
    return res.status(200).json(JSON.parse(raw));
  } catch (e) {
    return res.status(200).json({
      channel: 'BUILD_8',
      version: '4.1.8 (Build #8 • 2026-12-14 17:25)',
      build: 8,
      timestamp: '2026-12-14 17:25 IST',
      file: 'CyberRelay-LTS-v4.1.0.bin',
      downloadUrl: '/lts/CyberRelay-LTS-v4.1.0.bin'
    });
  }
};
