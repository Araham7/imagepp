import { defineConfig } from 'vite';
import react from '@vitejs/plugin-react';

// Builds into ../admin, which imagepp serves at /admin (ADMIN_DIR).
// `npm run dev` proxies the API to a local imagepp on port 4000.
export default defineConfig({
  base: '/admin/',
  plugins: [react()],
  build: {
    outDir: '../admin',
    emptyOutDir: true,
    assetsDir: 'assets',
    sourcemap: false,
    chunkSizeWarningLimit: 600,
  },
  server: {
    proxy: {
      '/api': 'http://localhost:4000',
      '/img': 'http://localhost:4000',
    },
  },
});
