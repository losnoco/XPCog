// Renders XPCog's OpenAPI document with Scalar (assets/scalar). Everything that
// would reach Scalar's servers is off, and the page's Content Security Policy
// allows connections to this player only. Cog's page, with the names changed.
//
// The token goes into Scalar's own authentication panel, which sends it as a
// bearer token with every request tried from the page. A player set to let
// this computer in without one needs nothing typed there.
Scalar.createApiReference('#app', {
	url: '/v1/openapi.json',
	// Try requests against the player that served this page, at whatever
	// address and port it was opened.
	servers: [{ url: window.location.origin, description: 'This XPCog' }],
	authentication: { preferredSecurityScheme: 'bearerAuth' },
	telemetry: false,
	agent: { disabled: true },
	mcp: { disabled: true },
	showDeveloperTools: 'never',
	documentDownloadType: 'json',
	metaData: { title: 'XPCog Remote Control API' },
});
