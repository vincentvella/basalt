import { RootProvider } from "fumadocs-ui/provider/next";
import type { Metadata } from "next";
import "./global.css";

const DESCRIPTION =
  "Basalt runs React Native apps on Linux, macOS and Windows, on React Native's own C++ core rather than on a browser engine.";

// The name is the problem this solves. "Basalt" is also an inference engine, a
// VPN client, a Minecraft launcher and a game, and a young site with few
// inbound links does not win that word -- a search for it returned everything
// but this. A bare <title>Basalt</title> gives an index nothing to tell them
// apart, so the title carries the identity instead, and the same string goes
// to Open Graph and Twitter rather than three spellings of one name.
//
// The docs pages already read "What Basalt is | Basalt" through the template
// below, which is why only the default needed this.
const TITLE = "Basalt: React Native for desktop (Linux, macOS, Windows)";

export const metadata: Metadata = {
  title: {
    default: TITLE,
    template: "%s | Basalt",
  },
  description: DESCRIPTION,
  metadataBase: new URL("https://basaltjs.dev"),
  // Without these a link to this site is a bare URL wherever it is posted.
  // The images come from the `opengraph-image` files, which Next attaches to
  // this metadata per route, so there is nothing to list here.
  // One canonical URL per page, which the site did not declare at all. Next
  // resolves a relative alternate against metadataBase, so "/" is the home
  // page and each route gets its own.
  alternates: {
    canonical: "/",
  },
  openGraph: {
    type: "website",
    siteName: "Basalt",
    title: TITLE,
    description: DESCRIPTION,
    url: "https://basaltjs.dev",
    locale: "en",
  },
  twitter: {
    card: "summary_large_image",
    title: TITLE,
    description: DESCRIPTION,
  },
};

/**
 * What this project is, in the vocabulary a machine reads.
 *
 * schema.org's SoftwareApplication, as JSON-LD. The meta tags above say how a
 * link should *look*; this says what the thing *is* -- a developer tool, free,
 * for three operating systems -- which is the part an index or an assistant
 * can act on. `alternateName` is where "BasaltJS" is declared, because the
 * bare word is shared with an inference engine, a VPN client and a game.
 *
 * Inlined rather than fetched: it is a few hundred bytes and it has to be in
 * the first response, since a crawler that does not run JavaScript is exactly
 * the reader it is for.
 */
const STRUCTURED_DATA = {
  "@context": "https://schema.org",
  "@type": "SoftwareApplication",
  name: "Basalt",
  alternateName: "BasaltJS",
  applicationCategory: "DeveloperApplication",
  description: DESCRIPTION,
  url: "https://basaltjs.dev",
  operatingSystem: "Linux, macOS, Windows",
  license: "https://opensource.org/licenses/MIT",
  offers: { "@type": "Offer", price: "0", priceCurrency: "USD" },
  codeRepository: "https://github.com/vincentvella/basalt",
  keywords:
    "react native, desktop, electron alternative, tauri alternative, gtk4, appkit, win32",
};

export default function Layout({ children }: LayoutProps<"/">) {
  return (
    <html lang="en" suppressHydrationWarning>
      <body className="flex flex-col min-h-screen">
        {/* eslint-disable-next-line react/no-danger */}
        <script
          type="application/ld+json"
          dangerouslySetInnerHTML={{ __html: JSON.stringify(STRUCTURED_DATA) }}
        />
        <RootProvider>{children}</RootProvider>
      </body>
    </html>
  );
}
