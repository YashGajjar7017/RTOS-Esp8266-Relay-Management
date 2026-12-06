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
      channel: 'LTS',
      version: '3.2.0-LTS',
      lockedUntilNewLtsRelease: true,
      immutable: true,
      file: 'CyberRelay-LTS-v3.2.0.bin',
      downloadUrl: '/lts/CyberRelay-LTS-v3.2.0.bin'
    });
  }
};
