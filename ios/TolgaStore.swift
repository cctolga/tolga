// The App Store purchase that unlocks AirPlay and Google Cast on the iPhone/iPad (StoreKit 2):
// one non-consumable product. TolgaIOS.mm asks it through the Objective-C names below (declared
// there by hand, as TolgaLiveActivity's are) and passes `owned` on to the AirPlay module
// (AirPlay::setStorePurchase). Everything here runs on the main thread.
import Foundation
import StoreKit

@objc(TolgaStore)
@MainActor
public final class TolgaStore: NSObject {
    // (App Store Connect: In-App Purchases, type Non-Consumable, this Product ID)
    static let productId = "app.tolga.player.cast"

    // Whether it is bought (and not refunded): read at start, then kept up to date.
    @objc public private(set) static var owned = false
    // Its price in the user's currency ("₺149,99"), "" until the App Store answered.
    @objc public private(set) static var price = ""
    // A purchase or restore is under way.
    @objc public private(set) static var busy = false
    // How the last purchase/restore ended: "", "bought", "pending", "cancelled", "failed",
    // "restored", "none" (restore found nothing). Read by the app, then cleared with clearResult.
    @objc public private(set) static var result = ""

    static var product: Product?
    static var changed: (() -> Void)?
    static var updates: Task<Void, Never>?

    // Once at start: `onChange` is called (on the main thread) whenever any of the above changes.
    @objc(start:)
    public static func start(_ onChange: @escaping () -> Void) {
        changed = onChange
        if updates == nil {
            // purchases made elsewhere (another device, Ask to Buy approved later) and refunds
            updates = Task { @MainActor in
                for await update in Transaction.updates {
                    if case .verified(let t) = update {
                        NSLog("[store] transaction update: %@ (revoked: %@)", t.productID, t.revocationDate == nil ? "no" : "yes")
                        await t.finish()
                    }
                    await readOwned()
                }
            }
        }
        Task { @MainActor in
            await readOwned()
            await loadProduct()
        }
    }

    @objc(buy)
    public static func buy() {
        guard !busy else { return }
        busy = true
        result = ""
        changed?()
        Task { @MainActor in
            defer {
                busy = false
                changed?()
            }
            if product == nil { await loadProduct() }
            guard let p = product else {
                NSLog("[store] buy: the product isn't available")
                result = "failed"
                return
            }
            do {
                switch try await p.purchase() {
                case .success(let verification):
                    switch verification {
                    case .verified(let t):
                        await t.finish()
                        NSLog("[store] bought: %@", t.productID)
                        await readOwned()
                        result = owned ? "bought" : "failed"
                    case .unverified(_, let error):
                        NSLog("[store] bought, but not verified: %@", error.localizedDescription)
                        result = "failed"
                    }
                case .pending:
                    NSLog("[store] purchase pending (Ask to Buy, or the bank)")
                    result = "pending"
                case .userCancelled:
                    NSLog("[store] purchase cancelled")
                    result = "cancelled"
                @unknown default:
                    result = "failed"
                }
            } catch {
                NSLog("[store] purchase failed: %@", error.localizedDescription)
                result = "failed"
            }
        }
    }

    // "Restore Purchase": asks the App Store again (it may ask the user to sign in).
    @objc(restore)
    public static func restore() {
        guard !busy else { return }
        busy = true
        result = ""
        changed?()
        Task { @MainActor in
            defer {
                busy = false
                changed?()
            }
            do {
                try await AppStore.sync()
            } catch {
                NSLog("[store] restore: %@", error.localizedDescription)
            }
            await readOwned()
            result = owned ? "restored" : "none"
            NSLog("[store] restore: %@", result)
        }
    }

    @objc(clearResult)
    public static func clearResult() { result = "" }

    // Whether the purchase is among the current entitlements (bought, not refunded).
    static func readOwned() async {
        var now = false
        for await entitlement in Transaction.currentEntitlements {
            if case .verified(let t) = entitlement, t.productID == productId, t.revocationDate == nil {
                now = true
            }
        }
        if now != owned { NSLog("[store] AirPlay and Google Cast: %@", now ? "owned" : "not owned") }
        owned = now
        changed?()
    }

    static func loadProduct() async {
        do {
            let found = try await Product.products(for: [productId])
            product = found.first
            price = product?.displayPrice ?? ""
            NSLog("[store] product %@: %@", productId, product == nil ? "not found in App Store Connect" : price)
        } catch {
            NSLog("[store] products: %@", error.localizedDescription)
        }
        changed?()
    }
}
